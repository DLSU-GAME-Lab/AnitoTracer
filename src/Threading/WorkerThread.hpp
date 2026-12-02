#pragma once

#include <atomic>
#include <chrono>
#include <stop_token>
#include <string>
#include <thread>

// Base class for a thread with its own long-running work. Derive, implement Run, and return from Run
// once the stop token asks for it.
//
//     class FileWatcher : public WorkerThread {
//     public:
//         FileWatcher() : WorkerThread("FileWatcher") {}
//         ~FileWatcher() override { Stop(); }   // required, see ~WorkerThread
//     protected:
//         void Run(std::stop_token stopToken) override {
//             while (!SleepFor(stopToken, std::chrono::seconds(1))) { Scan(); }
//         }
//     };
//
//     ThreadManager::GetInstance().CreateWorker<FileWatcher>();
//
// One-off work doesn't need a class: use ThreadManager::Submit.
// Start, RequestStop, Stop and the destructor belong to the thread that owns the object.
class WorkerThread {
public:
    explicit WorkerThread(std::string name);
    // A derived class must call Stop() in its own destructor: by the time this one runs its members are gone,
    // while Run may still be using them.
    virtual ~WorkerThread();

    WorkerThread(const WorkerThread&) = delete;
    WorkerThread& operator=(const WorkerThread&) = delete;

    bool Start();       // false if it is already running or the thread could not be created
    void RequestStop(); // asks Run to return, without waiting
    void Stop();        // asks, then waits until Run has returned

    bool IsRunning() const { return m_Running; }
    const std::string& GetName() const { return m_Name; } // also the name shown in the debugger

protected:
    // The thread's body. An exception that leaves it ends the thread and raises EVENT_THREAD_FAILED.
    // To wait for something, wait on a std::condition_variable_any with the stop token, so Stop can wake it.
    virtual void Run(std::stop_token stopToken) = 0;

    // Waits for the given time, or less if a stop is requested. True means: stop.
    static bool SleepFor(std::stop_token stopToken, std::chrono::milliseconds duration);

private:
    void ThreadMain(std::stop_token stopToken);
    void ReportFailure(const std::string& error);

    const std::string m_Name;
    std::atomic<bool> m_Running{ false };
    std::jthread m_Thread;
};
