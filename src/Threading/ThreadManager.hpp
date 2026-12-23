#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "EventDefines.hpp"
#include "Args/ThreadEventArgs.hpp"
#include "ScopedSubscription.hpp"
#include "EngineThreads.hpp"
#include "WorkerThread.hpp"

// Owns every thread the engine has. readme.md is the guide; in short:
//
// The engine threads run the program itself: Main, Render, UI and Game UI (EngineThreads.hpp).
//   RunOn         has one of them do something and waits for it
//   PostTo        has one of them do something and goes on
//   WaitFor       waits until one of them has nothing to do
//   SubscribeOn   handles an event on one of them
//
// The worker threads do the rest beside them.
//   Submit        a piece of work that ends soon and only computes, or reads a file: runs on the shared job threads
//   StartThread   a piece of work that blocks for long (waits for a process, a socket): runs on a thread of its own
//   CreateWorker  a thread that lives on: a QueueThread, or your own class derived from WorkerThread
//   AssetJobLoader / AsyncAssetLoader   loading assets
//
// Submit and StartThread take an optional last argument, onDone: called on the main thread with what the work returned.
//
// Rules for work on another thread:
//  - Engine objects are for the one thread that has the engine access (HasEngineAccess): Main, or the thread Main waits for
//    in RunOn. Workers never have it. Hand results back through onDone, the returned future or PostToMainThread.
//  - The device context is Render's while a frame is drawn. WaitFor(EngineThread::Render) first, to use it elsewhere or to
//    change or delete what a frame may be drawing. The asset loaders do so before every commit.
//  - Don't wait for another job from inside a job: with every job thread waiting, none is left to run it.
//  - Don't wait for the main thread from inside a job: the main thread may be waiting for that job.
//  - Events need no care: EventSystem::DispatchTo called without the engine access queues the event, so subscribers always
//    run where they may touch the engine.
class ThreadManager {
public:
    static ThreadManager& GetInstance();

    // Both from the main thread; Initialize records which thread that is.
    // jobThreadCount: 0 = choose from the processor. separateEngineThreads: false has Main do the work of the other engine
    // threads itself, in the same order, to find out whether a bug comes from the threads (--single-thread on the command line).
    void Initialize(unsigned int jobThreadCount = 0, bool separateEngineThreads = true);
    // Finishes the queued jobs, stops every thread, then delivers what is left for the main thread
    void Shutdown();

    bool IsInitialized() const { return m_Initialized; }
    std::size_t GetJobThreadCount() const { return m_JobThreads.size(); }

    // ---- Engine threads ----

    // True if this thread may touch engine objects now: the question to ask before doing so. Main may, except while it
    // waits in RunOn; then the thread it waits for may.
    bool HasEngineAccess() const { return m_EngineThreads.HasAccess(); }
    // True if this is that very thread. For what belongs to a thread, like a window to the one that made it.
    // With no separate thread for it, its work runs on Main and this is false.
    bool IsOn(EngineThread thread) const { return m_EngineThreads.IsOn(thread); }
    bool IsMainThread() const { return !m_Initialized || IsOn(EngineThread::Main); }
    bool HasThread(EngineThread thread) const { return m_EngineThreads.IsSeparate(thread); }

    // Has the thread do work and waits for it. Returns what work returned; what it threw is thrown here.
    // The caller needs the engine access, and work has it meanwhile, so work may do whatever the caller may.
    // Runs work at once if this is that thread already. Can be nested, also back to a thread that is waiting.
    template <typename F>
    std::invoke_result_t<F&> RunOn(EngineThread thread, std::string name, F&& work);

    // Has the thread do work after what it already has to do, and returns at once. Any thread may call it.
    // Work has no engine access, except on Main, where it runs in the next PumpMainThread: give it copies of what it needs.
    // If it throws, EVENT_JOB_FAILED is raised.
    template <typename F>
    void PostTo(EngineThread thread, std::string name, F&& work);

    // Waits until the thread has done everything it was given. With the engine access only, which is also what keeps
    // others from giving it more: after WaitFor(EngineThread::Render) no frame is drawn until the caller lets Main go on.
    void WaitFor(EngineThread thread) { m_EngineThreads.WaitFor(thread); }

    // Handles an event on one of the engine threads, as work posted to it with a copy of the arguments. For Main, a
    // ScopedSubscription is simpler and calls the handler at once.
    // Ending the subscription doesn't take back what is posted: WaitFor the thread before deleting what handler uses.
    template <typename TArgs, typename F>
    gbe::ScopedSubscription SubscribeOn(EngineThread thread, const std::string& eventName, F&& handler);

    // True while this thread is running a job (also a job that was run on its caller)
    static bool IsInsideJob();

    // ---- Jobs (callable from any thread) ----

    // Runs work on a job thread. The future carries its result, or the exception it threw.
    // Before Initialize and during Shutdown there are no job threads, and the work runs on the calling thread.
    template <typename F>
    std::future<std::invoke_result_t<std::decay_t<F>&>> Submit(std::string name, F&& work);

    // The same without a future: onDone gets the result on the main thread, in the next PumpMainThread. If work throws,
    // onDone isn't called and EVENT_JOB_FAILED is raised. onDone must not capture what may be gone by then.
    template <typename F, typename Done>
    void Submit(std::string name, F&& work, Done&& onDone);

    void WaitIdle(); // blocks until no job is queued or running. Not from a job.
    std::size_t GetPendingJobCount() const; // queued and running

    // ---- Threads of their own (with the engine access only) ----

    // Runs work(std::stop_token) once on a new thread. Shutdown waits for it, so work that can be cut short should watch
    // the token. onDone as in Submit; if work throws, EVENT_THREAD_FAILED is raised instead.
    // False if a thread with this name is still running, or it couldn't be started.
    template <typename F>
    bool StartThread(std::string name, F&& work);
    template <typename F, typename Done>
    bool StartThread(std::string name, F&& work, Done&& onDone);

    // Builds and starts a WorkerThread that the manager owns. nullptr if the name is taken or it didn't start.
    template <typename T, typename... Args>
    T* CreateWorker(Args&&... args);
    WorkerThread* FindWorker(const std::string& name) const;
    bool DestroyWorker(const std::string& name); // stops it, waits for it and deletes it

    // ---- Back to the main thread (callable from any thread) ----

    // PostTo(EngineThread::Main). The name is for the message if work throws (EVENT_JOB_FAILED)
    void PostToMainThread(std::string name, std::function<void()> work);
    // Dispatched by the next PumpMainThread, also when called with the engine access (EventSystem::DispatchTo dispatches at once then)
    void QueueEvent(std::string eventName, std::unique_ptr<gbe::EventArgs> args);
    // Main thread: runs the posted work and dispatches the queued events, in the order they arrived.
    // What arrives while it runs waits for the next call. Returns how many it handled. AnitoTracer_App calls it once a frame.
    std::size_t PumpMainThread();

private:
    class JobWorker;
    class FunctionThread;

    struct Job {
        std::string name;
        std::function<void()> work;
    };

    // Either posted work, or an event to dispatch
    struct MainThreadItem {
        std::string name; // of the work or the event
        std::function<void()> work;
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
    bool LaunchThread(std::uint64_t id, std::string name, std::function<void(std::stop_token)> body);
    void RemoveThread(std::uint64_t id); // one of StartThread's, whose work is done
    void StopAllThreads();

    // Runs work here and posts onDone with its result
    template <typename Work, typename Done>
    void RunThenPost(const std::string& name, Work&& work, std::shared_ptr<Done> onDone);

    std::atomic<bool> m_Initialized{ false };
    EngineThreads m_EngineThreads;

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

    // Changed with the engine access only. Declared last: the threads go before what they use.
    std::vector<std::unique_ptr<JobWorker>> m_JobThreads;
    std::vector<std::unique_ptr<WorkerThread>> m_Workers;
    std::atomic<std::uint64_t> m_LastThreadId{ 0 }; // tells StartThread's threads apart: a name can be used again
};

// ---------------------------------------------------------------------------------------------------------------

template <typename F>
std::invoke_result_t<F&> ThreadManager::RunOn(EngineThread thread, std::string name, F&& work)
{
    using Result = std::invoke_result_t<F&>;
    static_assert(!std::is_reference_v<Result>, "RunOn: return a pointer or a copy");

    if constexpr (std::is_void_v<Result>) {
        m_EngineThreads.Run(thread, std::move(name), [&work] { work(); });
    }
    else {
        std::optional<Result> result;
        m_EngineThreads.Run(thread, std::move(name), [&work, &result] { result.emplace(work()); });
        return std::move(*result);
    }
}

template <typename F>
void ThreadManager::PostTo(EngineThread thread, std::string name, F&& work)
{
    auto callable = std::make_shared<std::decay_t<F>>(std::forward<F>(work));
    std::function<void()> task = [callable = std::move(callable)] { (*callable)(); };

    if (thread == EngineThread::Main) PostToMainThread(std::move(name), std::move(task));
    else m_EngineThreads.Post(thread, std::move(name), std::move(task));
}

template <typename TArgs, typename F>
gbe::ScopedSubscription ThreadManager::SubscribeOn(EngineThread thread, const std::string& eventName, F&& handler)
{
    static_assert(std::is_copy_constructible_v<TArgs>, "SubscribeOn copies the arguments: they are gone when the thread gets to them");

    auto shared = std::make_shared<std::decay_t<F>>(std::forward<F>(handler));
    return gbe::ScopedSubscription::Create<TArgs>(eventName, [this, thread, eventName, shared](const TArgs* args) {
        PostTo(thread, eventName, [shared, copy = *args] { (*shared)(&copy); });
    });
}

// Callables are kept in shared_ptrs below so that ones that can only be moved (a captured unique_ptr, say) still fit in
// a std::function.

template <typename F>
std::future<std::invoke_result_t<std::decay_t<F>&>> ThreadManager::Submit(std::string name, F&& work)
{
    using Result = std::invoke_result_t<std::decay_t<F>&>;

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

template <typename F, typename Done>
void ThreadManager::Submit(std::string name, F&& work, Done&& onDone)
{
    auto callable = std::make_shared<std::decay_t<F>>(std::forward<F>(work));
    auto callback = std::make_shared<std::decay_t<Done>>(std::forward<Done>(onDone));

    std::string label = name;
    Enqueue({ std::move(name), [this, label = std::move(label), callable, callback = std::move(callback)]() mutable {
        RunThenPost(label, *callable, std::move(callback));
    } });
}

template <typename F>
bool ThreadManager::StartThread(std::string name, F&& work)
{
    auto callable = std::make_shared<std::decay_t<F>>(std::forward<F>(work));
    return LaunchThread(++m_LastThreadId, std::move(name), [callable](std::stop_token stopToken) { (*callable)(std::move(stopToken)); });
}

template <typename F, typename Done>
bool ThreadManager::StartThread(std::string name, F&& work, Done&& onDone)
{
    auto callable = std::make_shared<std::decay_t<F>>(std::forward<F>(work));
    const std::uint64_t id = ++m_LastThreadId;

    // The thread is removed first, so that onDone can start the next one under the same name
    auto finish = [this, id, onDone = std::decay_t<Done>(std::forward<Done>(onDone))](auto&&... result) mutable {
        RemoveThread(id);
        onDone(std::forward<decltype(result)>(result)...);
    };
    auto callback = std::make_shared<decltype(finish)>(std::move(finish));

    std::string label = name;
    return LaunchThread(id, std::move(name),
        [this, label = std::move(label), callable, callback = std::move(callback)](std::stop_token stopToken) mutable {
            RunThenPost(label, [&] { return (*callable)(std::move(stopToken)); }, std::move(callback));
        });
}

template <typename Work, typename Done>
void ThreadManager::RunThenPost(const std::string& name, Work&& work, std::shared_ptr<Done> onDone)
{
    // onDone is moved along, never copied: what it captured is then released on the main thread, right after it ran
    using Result = std::invoke_result_t<Work&>;
    if constexpr (std::is_void_v<Result>) {
        work();
        PostToMainThread(name, [onDone = std::move(onDone)] { (*onDone)(); });
    }
    else {
        auto result = std::make_shared<Result>(work());
        PostToMainThread(name, [onDone = std::move(onDone), result = std::move(result)] { (*onDone)(std::move(*result)); });
    }
}

template <typename T, typename... Args>
T* ThreadManager::CreateWorker(Args&&... args)
{
    static_assert(std::is_base_of_v<WorkerThread, T>, "CreateWorker needs a class derived from WorkerThread");

    auto worker = std::make_unique<T>(std::forward<Args>(args)...);
    T* created = worker.get();
    return AdoptWorker(std::move(worker)) ? created : nullptr;
}
