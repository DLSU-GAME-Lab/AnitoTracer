#include "EngineThreads.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
#endif

#include "ThreadManager.hpp"

const char* ToString(EngineThread thread)
{
    switch (thread) {
    case EngineThread::Main:   return "Main";
    case EngineThread::Render: return "Render";
    case EngineThread::UI:     return "UI";
    case EngineThread::GameUI: return "Game UI";
    case EngineThread::Count:  break;
    }
    return "?";
}

class EngineThreads::LaneThread final : public WorkerThread {
public:
    LaneThread(EngineThreads& threads, EngineThread thread)
        : WorkerThread(ToString(thread)), m_Threads(threads), m_Thread(thread) {
    }

protected:
    void Run(std::stop_token stopToken) override { m_Threads.RunLane(m_Thread, std::move(stopToken)); }

private:
    EngineThreads& m_Threads;
    const EngineThread m_Thread;
};

EngineThreads::EngineThreads() = default;

EngineThreads::~EngineThreads()
{
    Stop();
}

void EngineThreads::Start(bool separate)
{
    if (m_Started) return;

#ifdef _WIN32
    m_MainWake = CreateEventW(nullptr, FALSE, FALSE, nullptr); // resets itself when it has woken Main
#endif
    WorkerThread::NameCurrentThread(ToString(EngineThread::Main));

    Lane& main = Get(EngineThread::Main);
    main.id = std::this_thread::get_id();
    main.open = true;
    m_Holder = std::this_thread::get_id();
    m_Started = true;

    if (!separate) return;
    for (std::size_t index = 0; index < m_Lanes.size(); ++index) {
        const auto thread = static_cast<EngineThread>(index);
        if (thread == EngineThread::Main) continue;

        Lane& lane = Get(thread);
        lane.open = true;
        lane.thread = std::make_unique<LaneThread>(*this, thread);
        if (!lane.thread->Start()) { // reported by it. Whoever gives it work does the work, as without separate threads
            lane.open = false;
            lane.thread.reset();
        }
    }
}

void EngineThreads::Stop()
{
    if (!m_Started) return;

    for (Lane& lane : m_Lanes) {
        if (!lane.thread) continue;
        lane.thread->Stop(); // returns once its queue is empty
        lane.thread.reset();
        lane.id = std::thread::id{};
    }

    std::lock_guard lock(m_Mutex);
    Get(EngineThread::Main).open = false;
    m_Started = false;
#ifdef _WIN32
    if (m_MainWake) CloseHandle(m_MainWake);
    m_MainWake = nullptr;
#endif
}

bool EngineThreads::HasAccess() const
{
    // Before Start there is no other thread, and after Stop none is left
    return !m_Started || m_Holder.load() == std::this_thread::get_id();
}

bool EngineThreads::IsOn(EngineThread thread) const
{
    return Get(thread).id.load() == std::this_thread::get_id();
}

bool EngineThreads::IsSeparate(EngineThread thread) const
{
    std::lock_guard lock(m_Mutex);
    return Get(thread).thread != nullptr;
}

// ---- Giving work ----

void EngineThreads::Run(EngineThread thread, std::string name, const std::function<void()>& work)
{
    // Only one thread has the access, and those it came from wait for it. So whoever is asked here is either idle, busy
    // with posted work that never waits, or waiting and ready to serve: it can't end in a deadlock.
    if (!HasAccess()) {
        throw std::logic_error("RunOn(" + std::string(ToString(thread)) + ", \"" + name + "\") needs engine access. Use PostTo");
    }

    Lane& lane = Get(thread);
    Call call;
    {
        std::unique_lock lock(m_Mutex);
        if (!IsOn(thread) && lane.open) {
            lane.tasks.push_back({ std::move(name), [&work] { work(); }, &call });
            Wake(lane);
            WaitServing(lock, [&call] { return call.done; });
            lock.unlock();

            if (call.error) std::rethrow_exception(call.error);
            return;
        }
    }
    work();
}

void EngineThreads::Post(EngineThread thread, std::string name, std::function<void()> work)
{
    Lane& lane = Get(thread);
    Task task{ std::move(name), std::move(work) };
    {
        std::lock_guard lock(m_Mutex);
        if (lane.open) {
            lane.tasks.push_back(std::move(task));
            Wake(lane);
            return;
        }
    }
    Execute(task, thread);
}

void EngineThreads::WaitFor(EngineThread thread)
{
    if (!m_Started || IsOn(thread)) return;
    if (!HasAccess()) {
        std::cerr << "[Threading] WaitFor(" << ToString(thread) << ") ignored: it needs engine access" << std::endl;
        return;
    }

    Lane& lane = Get(thread);
    std::unique_lock lock(m_Mutex);
    // One that waits itself waits for this thread, and does nothing until it is done
    const auto isIdle = [&lane] { return !lane.open || lane.waiting > 0 || (lane.tasks.empty() && !lane.busy); };
    if (!isIdle()) WaitServing(lock, isIdle);
}

// ---- Doing it ----

void EngineThreads::RunLane(EngineThread thread, std::stop_token stopToken)
{
    Lane& lane = Get(thread);
    lane.id = std::this_thread::get_id();

    std::unique_lock lock(m_Mutex);
    // False only when asked to stop with nothing left to do
    while (lane.wake.wait(lock, stopToken, [&lane] { return !lane.tasks.empty(); })) {
        {
            Task task = std::move(lane.tasks.front());
            lane.tasks.pop_front();
            lane.busy = true;
            lock.unlock();
            Execute(task, thread);
        } // what the task held on to is released before the thread counts as idle
        lock.lock();
        lane.busy = false;
        WakeWaiting();
    }
    lane.open = false;
}

void EngineThreads::Execute(Task& task, EngineThread thread)
{
    if (!task.call) {
        const auto report = [&task, thread](std::string error) {
            ThreadManager::GetInstance().QueueEvent(EVENT_JOB_FAILED,
                std::make_unique<JobEventArgs>(std::move(task.name), ToString(thread), std::move(error)));
        };
        try {
            task.work();
        }
        catch (const std::exception& exception) {
            report(exception.what());
        }
        catch (...) {
            report("unknown error");
        }
        return;
    }

    m_Holder = std::this_thread::get_id();
    std::exception_ptr error;
    try {
        task.work();
    }
    catch (...) {
        error = std::current_exception();
    }
    m_Holder = std::thread::id{}; // the thread that waits takes it back

    std::lock_guard lock(m_Mutex);
    task.call->error = std::move(error);
    task.call->done = true; // the call is gone from here on
    WakeWaiting();
}

// ---- Waiting ----

void EngineThreads::WaitServing(std::unique_lock<std::mutex>& lock, const std::function<bool()>& done)
{
    // Only a thread with the engine access waits, and only an engine thread can have it
    Lane& self = *std::find_if(m_Lanes.begin(), m_Lanes.end(),
        [](const Lane& lane) { return lane.id.load() == std::this_thread::get_id(); });

    // Given up while waiting, also when it goes to nobody. On Main a window message can arrive in the wait, and what
    // handles it must not touch what the other thread is using.
    m_Holder = std::thread::id{};
    ++self.waiting;

    while (!done()) {
        // A thread that waits still does what it is asked to: a panel, for one, has Main open a file dialog.
        // What was posted stays for later.
        const auto asked = std::find_if(self.tasks.begin(), self.tasks.end(), [](const Task& task) { return task.call != nullptr; });
        if (asked == self.tasks.end()) {
            Sleep(self, lock);
            continue;
        }

        Task task = std::move(*asked);
        self.tasks.erase(asked);
        lock.unlock();
        Execute(task, static_cast<EngineThread>(&self - m_Lanes.data()));
        lock.lock();
    }

    --self.waiting;
    m_Holder = std::this_thread::get_id();
}

void EngineThreads::Sleep(Lane& lane, std::unique_lock<std::mutex>& lock)
{
#ifdef _WIN32
    // Main owns the window. Windows, a driver or another program may send it a message and wait for the answer, so it has
    // to answer here too. Only sent ones: input stays in the queue until the next frame asks for it. It wakes on input all
    // the same: Windows calls a thread that waits for less "not responding" after 5 s, however often it reads its input.
    if (m_MainWake && &lane == &Get(EngineThread::Main)) {
        lock.unlock();
        if (MsgWaitForMultipleObjectsEx(1, &m_MainWake, INFINITE, QS_ALLINPUT, 0) == WAIT_OBJECT_0 + 1) {
            // Marks what woke it as seen. Without this, input left in the queue ends every wait at once and Main spins,
            // which slows the thread it waits for. Before the peek, so a message sent in between still wakes it.
            GetQueueStatus(QS_ALLINPUT);
            MSG message;
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
        lock.lock();
        return;
    }
#endif
    lane.wake.wait(lock);
}

void EngineThreads::Wake(Lane& lane)
{
#ifdef _WIN32
    if (m_MainWake && &lane == &Get(EngineThread::Main)) {
        SetEvent(m_MainWake);
        return;
    }
#endif
    lane.wake.notify_all();
}

void EngineThreads::WakeWaiting()
{
    for (Lane& lane : m_Lanes) {
        if (lane.waiting > 0) Wake(lane);
    }
}
