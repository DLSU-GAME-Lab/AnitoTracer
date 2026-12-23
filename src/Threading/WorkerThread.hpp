#pragma once

#include <atomic>
#include <chrono>
#include <stop_token>
#include <string>
#include <thread>

// Base class for a kind of thread the engine doesn't have yet: one with its own long-running work and its own members.
// Derive, implement Run, and return from Run once the stop token asks for it.
//
//     class FileWatcher : public WorkerThread {
//     public:
//         explicit FileWatcher(std::filesystem::path folder) : WorkerThread("File watcher"), m_Folder(std::move(folder)) {}
//     protected:
//         void Run(std::stop_token stopToken) override {
//             while (!SleepFor(stopToken, std::chrono::seconds(1))) { Scan(m_Folder); }
//         }
//     };
//
//     FileWatcher* watcher = ThreadManager::GetInstance().CreateWorker<FileWatcher>("Assets");
//
// Only ThreadManager starts, stops and deletes one, always in that order, so a derived class needs no destructor of its
// own to be safe. Many threads don't need a class at all: see readme.md for ThreadManager::Submit, StartThread and
// QueueThread.
class WorkerThread {
public:
    virtual ~WorkerThread() = default;

    WorkerThread(const WorkerThread&) = delete;
    WorkerThread& operator=(const WorkerThread&) = delete;

    void RequestStop() { m_Thread.request_stop(); } // asks Run to return, without waiting. ThreadManager::DestroyWorker waits
    bool IsRunning() const { return m_Running; }
    const std::string& GetName() const { return m_Name; } // also the name shown in the debugger

    // Waits for the given time, or less if a stop is requested. True means: stop.
    static bool SleepFor(std::stop_token stopToken, std::chrono::milliseconds duration);

protected:
    explicit WorkerThread(std::string name);

    // The thread's body. An exception that leaves it ends the thread and raises EVENT_THREAD_FAILED.
    // To wait for something, wait on a std::condition_variable_any with the stop token, so a stop can wake it.
    virtual void Run(std::stop_token stopToken) = 0;

private:
    friend class ThreadManager;
    friend class EngineThreads;

    static void NameCurrentThread(const std::string& name); // what the debugger shows

    bool Start(); // false if the thread could not be created
    void Stop();  // asks, then waits until Run has returned

    void ThreadMain(std::stop_token stopToken);
    void ReportFailure(const std::string& error);

    const std::string m_Name;
    std::atomic<bool> m_Running{ false };
    std::jthread m_Thread;
};
