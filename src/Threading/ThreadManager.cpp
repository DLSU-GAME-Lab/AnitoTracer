#include "ThreadManager.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>

namespace {
    // The default stops here: more threads than this have not been shown to help any work the engine has
    constexpr unsigned int kMaxDefaultJobThreads = 8;
    // Posted work may post more; Shutdown follows that this far
    constexpr int kShutdownPumpRounds = 8;

    // Set while this thread is inside a job, on a job thread or not
    thread_local bool t_InJob = false;

    // Runs work. False if it threw, with what it said in error.
    template <typename Work>
    bool Attempt(Work&& work, std::string& error)
    {
        try {
            work();
            return true;
        }
        catch (const std::exception& exception) {
            error = exception.what();
        }
        catch (...) {
            error = "unknown error";
        }
        return false;
    }

    // EventSystem::DispatchTo asks this first: an event from a thread whose subscribers couldn't touch the engine is
    // queued instead of dispatched there
    bool QueueWithoutEngineAccess(const std::string& eventName, std::unique_ptr<gbe::EventArgs>& args)
    {
        ThreadManager& threads = ThreadManager::GetInstance();
        if (threads.HasEngineAccess()) return false;
        threads.QueueEvent(eventName, std::move(args));
        return true;
    }
}

class ThreadManager::JobWorker final : public WorkerThread {
public:
    JobWorker(ThreadManager& manager, std::string name)
        : WorkerThread(std::move(name)), m_Manager(manager) {
    }

protected:
    void Run(std::stop_token stopToken) override
    {
        m_Manager.RunJobs(std::move(stopToken), GetName());
    }

private:
    ThreadManager& m_Manager;
};

// What StartThread makes
class ThreadManager::FunctionThread final : public WorkerThread {
public:
    FunctionThread(std::uint64_t id, std::string name, std::function<void(std::stop_token)> body)
        : WorkerThread(std::move(name)), m_Id(id), m_Body(std::move(body)) {
    }

    std::uint64_t GetId() const { return m_Id; }

protected:
    void Run(std::stop_token stopToken) override { m_Body(std::move(stopToken)); }

private:
    const std::uint64_t m_Id;
    std::function<void(std::stop_token)> m_Body;
};

ThreadManager& ThreadManager::GetInstance()
{
    static ThreadManager instance;
    return instance;
}

bool ThreadManager::IsInsideJob()
{
    return t_InJob;
}

ThreadManager::ThreadManager() = default;

ThreadManager::~ThreadManager()
{
    // Only does anything if Shutdown was never called. Nothing is delivered: the subscribers may be gone.
    StopAllThreads();
}

void ThreadManager::Initialize(unsigned int jobThreadCount, bool separateEngineThreads)
{
    if (m_Initialized) return;
    m_EngineThreads.Start(separateEngineThreads);
    gbe::EventSystem::SetDispatchRouter(&QueueWithoutEngineAccess);

    if (jobThreadCount == 0) {
        const unsigned int processors = std::thread::hardware_concurrency(); // 0 if unknown
        // One is left for Main. Render and the UI threads share what the jobs leave: they work in turns with Main much of the time
        jobThreadCount = std::clamp(processors > 1 ? processors - 1 : 1u, 1u, kMaxDefaultJobThreads);
    }

    {
        std::lock_guard lock(m_JobMutex);
        m_AcceptingJobs = true;
    }
    for (unsigned int index = 0; index < jobThreadCount; ++index) {
        auto worker = std::make_unique<JobWorker>(*this, "Job " + std::to_string(index));
        if (worker->Start()) m_JobThreads.push_back(std::move(worker));
    }
    if (m_JobThreads.empty()) {
        std::lock_guard lock(m_JobMutex);
        m_AcceptingJobs = false; // jobs run on whoever submits them
    }

    m_Initialized = true;
    std::cout << "[Threading] " << (separateEngineThreads ? "Main, Render, UI and Game UI threads, " : "Main thread only, ")
        << m_JobThreads.size() << " job threads" << std::endl;
}

void ThreadManager::Shutdown()
{
    if (!m_Initialized) return;
    if (!IsMainThread()) {
        std::cerr << "[Threading] Shutdown ignored: not on the main thread" << std::endl;
        return;
    }

    StopAllThreads();
    m_Initialized = false;

    for (int round = 0; round < kShutdownPumpRounds && PumpMainThread() > 0; ++round) {}

    // Whatever is still queued is dropped now, while what it holds can still be released
    std::vector<MainThreadItem> dropped;
    {
        std::lock_guard lock(m_MainMutex);
        dropped.swap(m_MainQueue);
    }
}

void ThreadManager::StopAllThreads()
{
    {
        std::lock_guard lock(m_JobMutex);
        m_AcceptingJobs = false;
    }

    // Own workers first, newest first: they may be feeding the job threads. All are asked before any is waited for.
    for (auto& worker : m_Workers) worker->RequestStop();
    for (auto worker = m_Workers.rbegin(); worker != m_Workers.rend(); ++worker) {
        (*worker)->Stop();
    }
    // A job thread returns only once the queue is empty
    for (auto& worker : m_JobThreads) worker->RequestStop();
    for (auto& worker : m_JobThreads) worker->Stop();

    m_Workers.clear();
    m_JobThreads.clear();

    // Last, since the others may post to them. A frame that is being drawn is finished.
    m_EngineThreads.Stop();
    gbe::EventSystem::SetDispatchRouter(nullptr);
}

void ThreadManager::Enqueue(Job job)
{
    {
        std::unique_lock lock(m_JobMutex);
        ++m_PendingJobs;
        if (m_AcceptingJobs) {
            m_Jobs.push_back(std::move(job));
            lock.unlock();
            m_JobAvailable.notify_one();
            return;
        }
    }

    Execute(job, "(caller)");
}

void ThreadManager::RunJobs(std::stop_token stopToken, const std::string& threadName)
{
    while (true) {
        Job job;
        {
            std::unique_lock lock(m_JobMutex);
            // False only when asked to stop with nothing left to do
            if (!m_JobAvailable.wait(lock, stopToken, [this] { return !m_Jobs.empty(); })) return;
            job = std::move(m_Jobs.front());
            m_Jobs.pop_front();
        }
        Execute(job, threadName);
    }
}

void ThreadManager::Execute(Job& job, const std::string& threadName)
{
    const bool wasInJob = t_InJob; // a job that runs on its caller may be inside another job
    t_InJob = true;

    const auto begin = std::chrono::steady_clock::now();
    std::string error;
    const bool failed = !Attempt(job.work, error);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    job.work = nullptr; // let go of what it captured before the job counts as finished
    t_InJob = wasInJob;

    QueueEvent(failed ? EVENT_JOB_FAILED : EVENT_JOB_COMPLETED,
        std::make_unique<JobEventArgs>(job.name, threadName, std::move(error), seconds));

    std::lock_guard lock(m_JobMutex);
    ++(failed ? m_FailedSinceIdle : m_CompletedSinceIdle);
    if (--m_PendingJobs == 0) {
        QueueEvent(EVENT_JOBS_IDLE, std::make_unique<JobsIdleArgs>(m_CompletedSinceIdle, m_FailedSinceIdle));
        m_CompletedSinceIdle = 0;
        m_FailedSinceIdle = 0;
        m_Idle.notify_all();
    }
}

void ThreadManager::WaitIdle()
{
    if (t_InJob) {
        std::cerr << "[Threading] WaitIdle ignored: a job cannot wait for all jobs, itself included" << std::endl;
        return;
    }

    std::unique_lock lock(m_JobMutex);
    m_Idle.wait(lock, [this] { return m_PendingJobs == 0; });
}

std::size_t ThreadManager::GetPendingJobCount() const
{
    std::lock_guard lock(m_JobMutex);
    return m_PendingJobs;
}

bool ThreadManager::AdoptWorker(std::unique_ptr<WorkerThread> worker)
{
    if (!m_Initialized || !HasEngineAccess()) {
        std::cerr << "[Threading] '" << worker->GetName() << "' not created: needs an initialized ThreadManager and the engine access" << std::endl;
        return false;
    }

    // Threads from StartThread that have ended go now: nobody holds a pointer to them, and their names are free again
    std::erase_if(m_Workers, [](const std::unique_ptr<WorkerThread>& other) {
        return !other->IsRunning() && dynamic_cast<const FunctionThread*>(other.get()) != nullptr;
    });

    if (FindWorker(worker->GetName())) {
        std::cerr << "[Threading] '" << worker->GetName() << "' not created: the name is taken" << std::endl;
        return false;
    }
    if (!worker->Start()) return false;

    m_Workers.push_back(std::move(worker));
    return true;
}

bool ThreadManager::LaunchThread(std::uint64_t id, std::string name, std::function<void(std::stop_token)> body)
{
    return AdoptWorker(std::make_unique<FunctionThread>(id, std::move(name), std::move(body)));
}

void ThreadManager::RemoveThread(std::uint64_t id)
{
    // Its work is done, so this waits for no more than the thread's last few instructions
    std::erase_if(m_Workers, [id](const std::unique_ptr<WorkerThread>& worker) {
        const auto* thread = dynamic_cast<const FunctionThread*>(worker.get());
        if (!thread || thread->GetId() != id) return false;
        worker->Stop();
        return true;
    });
}

WorkerThread* ThreadManager::FindWorker(const std::string& name) const
{
    for (const auto& worker : m_Workers) {
        if (worker->GetName() == name) return worker.get();
    }
    return nullptr;
}

bool ThreadManager::DestroyWorker(const std::string& name)
{
    if (!HasEngineAccess()) return false;

    const auto found = std::find_if(m_Workers.begin(), m_Workers.end(),
        [&name](const std::unique_ptr<WorkerThread>& worker) { return worker->GetName() == name; });
    if (found == m_Workers.end()) return false;

    (*found)->Stop();
    m_Workers.erase(found);
    return true;
}

void ThreadManager::PostToMainThread(std::string name, std::function<void()> work)
{
    if (!work) return;

    std::lock_guard lock(m_MainMutex);
    m_MainQueue.push_back({ std::move(name), std::move(work), nullptr });
}

void ThreadManager::QueueEvent(std::string eventName, std::unique_ptr<gbe::EventArgs> args)
{
    std::lock_guard lock(m_MainMutex);
    m_MainQueue.push_back({ std::move(eventName), nullptr, std::move(args) });
}

std::size_t ThreadManager::PumpMainThread()
{
    if (!IsMainThread() || !HasEngineAccess()) {
        std::cerr << "[Threading] PumpMainThread ignored: not on the main thread" << std::endl;
        return 0;
    }

    std::vector<MainThreadItem> items;
    {
        std::lock_guard lock(m_MainMutex);
        items.swap(m_MainQueue);
    }

    // One that throws must not take the rest of the queue with it
    for (auto& item : items) {
        std::string error;
        if (item.work) {
            if (!Attempt(item.work, error)) {
                QueueEvent(EVENT_JOB_FAILED, std::make_unique<JobEventArgs>(item.name, "(main thread)", std::move(error)));
            }
            item.work = nullptr;
        }
        else if (!Attempt([&item] { gbe::EventSystem::DispatchTo(item.name, std::move(item.args)); }, error)) {
            // Not an event: whoever listens to it may be the one that threw
            std::cerr << "[Threading] A subscriber of " << item.name << " threw: " << error << std::endl;
        }
    }
    return items.size();
}
