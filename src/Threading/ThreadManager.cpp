#include "ThreadManager.hpp"

#include <algorithm>
#include <iostream>

namespace {
    // The default stops here: more threads than this have not been shown to help any work the engine has
    constexpr unsigned int kMaxDefaultJobThreads = 8;
    // Posted work may post more; Shutdown follows that this far
    constexpr int kShutdownPumpRounds = 8;

    // Set while this thread is inside a job, on a job thread or not
    thread_local bool t_InJob = false;
}

class ThreadManager::JobWorker final : public WorkerThread {
public:
    JobWorker(ThreadManager& manager, std::string name)
        : WorkerThread(std::move(name)), m_Manager(manager) {
    }

    ~JobWorker() override { Stop(); }

protected:
    void Run(std::stop_token stopToken) override
    {
        m_Manager.RunJobs(std::move(stopToken), GetName());
    }

private:
    ThreadManager& m_Manager;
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

void ThreadManager::Initialize(unsigned int jobThreadCount)
{
    if (m_Initialized) return;
    m_MainThreadId = std::this_thread::get_id();

    if (jobThreadCount == 0) {
        const unsigned int processors = std::thread::hardware_concurrency(); // 0 if unknown
        // One is left for the main thread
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
    std::cout << "[Threading] " << m_JobThreads.size() << " job threads" << std::endl;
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

    // Own workers first, newest first: they may be feeding the job threads
    for (auto worker = m_Workers.rbegin(); worker != m_Workers.rend(); ++worker) {
        (*worker)->Stop();
    }
    // A job thread returns only once the queue is empty
    for (auto& worker : m_JobThreads) worker->RequestStop();
    for (auto& worker : m_JobThreads) worker->Stop();

    m_Workers.clear();
    m_JobThreads.clear();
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

    bool failed = false;
    std::string error;
    try {
        job.work();
    }
    catch (const std::exception& exception) {
        failed = true;
        error = exception.what();
    }
    catch (...) {
        failed = true;
        error = "unknown error";
    }
    job.work = nullptr; // let go of what it captured before the job counts as finished
    t_InJob = wasInJob;

    QueueEvent(failed ? EVENT_JOB_FAILED : EVENT_JOB_COMPLETED,
        std::make_unique<JobEventArgs>(job.name, threadName, std::move(error)));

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
    if (!m_Initialized || !IsMainThread()) {
        std::cerr << "[Threading] '" << worker->GetName() << "' not created: needs an initialized ThreadManager and the main thread" << std::endl;
        return false;
    }
    if (FindWorker(worker->GetName())) {
        std::cerr << "[Threading] '" << worker->GetName() << "' not created: the name is taken" << std::endl;
        return false;
    }
    if (!worker->Start()) return false;

    m_Workers.push_back(std::move(worker));
    return true;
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
    if (!IsMainThread()) return false;

    const auto found = std::find_if(m_Workers.begin(), m_Workers.end(),
        [&name](const std::unique_ptr<WorkerThread>& worker) { return worker->GetName() == name; });
    if (found == m_Workers.end()) return false;

    (*found)->Stop();
    m_Workers.erase(found);
    return true;
}

void ThreadManager::PostToMainThread(std::function<void()> work)
{
    if (!work) return;

    std::lock_guard lock(m_MainMutex);
    m_MainQueue.push_back({ std::move(work), {}, nullptr });
}

void ThreadManager::QueueEvent(std::string eventName, std::unique_ptr<gbe::EventArgs> args)
{
    std::lock_guard lock(m_MainMutex);
    m_MainQueue.push_back({ nullptr, std::move(eventName), std::move(args) });
}

std::size_t ThreadManager::PumpMainThread()
{
    if (m_MainThreadId != std::thread::id{} && !IsMainThread()) {
        std::cerr << "[Threading] PumpMainThread ignored: not on the main thread" << std::endl;
        return 0;
    }

    std::vector<MainThreadItem> items;
    {
        std::lock_guard lock(m_MainMutex);
        items.swap(m_MainQueue);
    }

    for (auto& item : items) {
        if (item.work) item.work();
        else gbe::EventSystem::DispatchTo(item.eventName, std::move(item.args));
    }
    return items.size();
}
