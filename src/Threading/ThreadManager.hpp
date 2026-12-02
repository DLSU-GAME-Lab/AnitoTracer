#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "EventDefines.hpp"
#include "Args/ThreadEventArgs.hpp"
#include "WorkerThread.hpp"

// Owns the engine's threads:
//  - job threads, which run whatever is passed to Submit,
//  - long-running WorkerThreads made with CreateWorker,
//  - the queue that carries work and events back to the main thread, emptied by PumpMainThread once per frame.
//
// Rules for work on another thread:
//  - Engine objects and the immediate device context are main thread only. Hand results back through the
//    returned future or PostToMainThread.
//  - Don't wait for another job from inside a job: with every job thread waiting, none is left to run it.
//  - Don't wait for the main thread from inside a job: the main thread may be waiting for that job.
class ThreadManager {
public:
    static ThreadManager& GetInstance();

    // Both from the main thread; Initialize records which thread that is. 0 = choose from the processor.
    void Initialize(unsigned int jobThreadCount = 0);
    // Finishes the queued jobs, stops every thread, then delivers what is left for the main thread
    void Shutdown();

    bool IsInitialized() const { return m_Initialized; }
    bool IsMainThread() const { return std::this_thread::get_id() == m_MainThreadId; }
    std::size_t GetJobThreadCount() const { return m_JobThreads.size(); }
    // True while this thread is running a job (also a job that was run on its caller)
    static bool IsInsideJob();

    // ---- Jobs (callable from any thread) ----

    // Runs work on a job thread. The future carries its result, or the exception it threw.
    // Before Initialize and during Shutdown there are no job threads, and the work runs on the calling thread.
    template <typename F>
    std::future<std::invoke_result_t<std::decay_t<F>&>> Submit(std::string name, F&& work);

    void WaitIdle(); // blocks until no job is queued or running. Not from a job.
    std::size_t GetPendingJobCount() const; // queued and running

    // ---- Long-running workers (main thread only) ----

    // Builds and starts a WorkerThread that the manager owns. nullptr if the name is taken or it didn't start.
    template <typename T, typename... Args>
    T* CreateWorker(Args&&... args);
    WorkerThread* FindWorker(const std::string& name) const;
    bool DestroyWorker(const std::string& name); // stops it, waits for it and deletes it

    // ---- Back to the main thread (callable from any thread) ----

    void PostToMainThread(std::function<void()> work);
    // Dispatched through gbe::EventSystem by the next PumpMainThread, so subscribers run on the main thread
    void QueueEvent(std::string eventName, std::unique_ptr<gbe::EventArgs> args);
    // Main thread: runs the posted work and dispatches the queued events, in the order they arrived.
    // What arrives while it runs waits for the next call. Returns how many it handled.
    std::size_t PumpMainThread();

private:
    class JobWorker;

    struct Job {
        std::string name;
        std::function<void()> work;
    };

    // Either posted work, or an event to dispatch
    struct MainThreadItem {
        std::function<void()> work;
        std::string eventName;
        std::unique_ptr<gbe::EventArgs> args;
    };

    ThreadManager();
    ~ThreadManager();
    ThreadManager(const ThreadManager&) = delete;
    ThreadManager& operator=(const ThreadManager&) = delete;

    void Enqueue(Job job);
    void RunJobs(std::stop_token stopToken, const std::string& threadName);
    void Execute(Job& job, const std::string& threadName);
    bool AdoptWorker(std::unique_ptr<WorkerThread> worker);
    void StopAllThreads();

    std::atomic<bool> m_Initialized{ false };
    std::thread::id m_MainThreadId;

    // Jobs, guarded by m_JobMutex
    mutable std::mutex m_JobMutex;
    std::condition_variable_any m_JobAvailable;
    std::condition_variable m_Idle;
    std::deque<Job> m_Jobs;
    std::size_t m_PendingJobs = 0;
    std::size_t m_CompletedSinceIdle = 0;
    std::size_t m_FailedSinceIdle = 0;
    bool m_AcceptingJobs = false;

    // Main thread queue, guarded by m_MainMutex
    std::mutex m_MainMutex;
    std::vector<MainThreadItem> m_MainQueue;

    // Changed on the main thread only. Declared last: the threads go before what they use.
    std::vector<std::unique_ptr<JobWorker>> m_JobThreads;
    std::vector<std::unique_ptr<WorkerThread>> m_Workers;
};

template <typename F>
std::future<std::invoke_result_t<std::decay_t<F>&>> ThreadManager::Submit(std::string name, F&& work)
{
    using Result = std::invoke_result_t<std::decay_t<F>&>;

    // Shared so that work which can only be moved (a captured unique_ptr, say) still fits in a std::function
    auto callable = std::make_shared<std::decay_t<F>>(std::forward<F>(work));
    auto promise = std::make_shared<std::promise<Result>>();
    std::future<Result> future = promise->get_future();

    Enqueue({ std::move(name), [callable, promise] {
        try {
            if constexpr (std::is_void_v<Result>) {
                (*callable)();
                promise->set_value();
            }
            else {
                promise->set_value((*callable)());
            }
        }
        catch (...) {
            promise->set_exception(std::current_exception());
            throw; // Execute turns it into EVENT_JOB_FAILED, so a failure nobody waits for still shows
        }
    } });

    return future;
}

template <typename T, typename... Args>
T* ThreadManager::CreateWorker(Args&&... args)
{
    static_assert(std::is_base_of_v<WorkerThread, T>, "CreateWorker needs a class derived from WorkerThread");

    auto worker = std::make_unique<T>(std::forward<Args>(args)...);
    T* created = worker.get();
    return AdoptWorker(std::move(worker)) ? created : nullptr;
}
