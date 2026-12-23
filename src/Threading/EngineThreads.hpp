#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>

// The threads the engine itself runs on, for as long as it runs.
// To add one (audio, physics), add it before Count and name it in ToString. ThreadManager then starts and stops it, and
// RunOn, PostTo, WaitFor and SubscribeOn work with it. readme.md, "Adding an engine thread", says how to split the work.
enum class EngineThread : std::size_t {
    Main,   // the thread the program started on: the window, the scene, scripts, physics, loading
    Render, // draws every view and shows the frame; the only one that uses the device context while a frame is drawn
    UI,     // the editor's ImGui panels
    GameUI, // the ImGui the game draws itself, while it plays. In a build without the editor, all of the UI
    Count
};

const char* ToString(EngineThread thread);

// The part of ThreadManager that runs the engine threads. Use it through ThreadManager.
//
// Engine access: exactly one thread at a time may touch engine objects. That is Main, until it calls Run: then it waits,
// and the thread that does the work has the access instead, until the work is done. That thread may pass it on in the
// same way, also back to a thread that is waiting. Posted work never has it.
class EngineThreads {
public:
    EngineThreads();
    ~EngineThreads();
    EngineThreads(const EngineThreads&) = delete;
    EngineThreads& operator=(const EngineThreads&) = delete;

    // The calling thread becomes Main. The others are started, unless separate is false: then Main does their work.
    void Start(bool separate);
    void Stop(); // finishes what was posted. Afterwards everything runs on the caller, as before Start

    bool HasAccess() const;
    bool IsOn(EngineThread thread) const;
    bool IsSeparate(EngineThread thread) const;

    // Any thread but Main as the target of Post: Main has ThreadManager's queue
    void Run(EngineThread thread, std::string name, const std::function<void()>& work);
    void Post(EngineThread thread, std::string name, std::function<void()> work);
    void WaitFor(EngineThread thread);

private:
    class LaneThread;

    // Run's side of a task: it lives on the waiting thread's stack
    struct Call {
        bool done = false;
        std::exception_ptr error;
    };

    struct Task {
        std::string name;
        std::function<void()> work;
        Call* call = nullptr; // null for posted work
    };

    // What one engine thread has to do. Guarded by m_Mutex, but for the id.
    struct Lane {
        std::atomic<std::thread::id> id;
        bool open = false; // takes tasks
        bool busy = false; // in a task
        int waiting = 0;   // how deep it is in WaitServing
        std::deque<Task> tasks;
        std::condition_variable_any wake;
        std::unique_ptr<LaneThread> thread; // none for Main
    };

    Lane& Get(EngineThread thread) { return m_Lanes[static_cast<std::size_t>(thread)]; }
    const Lane& Get(EngineThread thread) const { return m_Lanes[static_cast<std::size_t>(thread)]; }

    void RunLane(EngineThread thread, std::stop_token stopToken);
    void Execute(Task& task, EngineThread thread);
    void WaitServing(std::unique_lock<std::mutex>& lock, const std::function<bool()>& done);
    void Sleep(Lane& lane, std::unique_lock<std::mutex>& lock);
    void Wake(Lane& lane);
    void WakeWaiting();

    std::atomic<bool> m_Started{ false };
    std::atomic<std::thread::id> m_Holder; // who has the engine access; nobody while it changes hands
    mutable std::mutex m_Mutex;
    std::array<Lane, static_cast<std::size_t>(EngineThread::Count)> m_Lanes;
    void* m_MainWake = nullptr; // Windows: the event that wakes Main, which also has to answer other windows meanwhile
};
