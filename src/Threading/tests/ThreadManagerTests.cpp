#include "ThreadManager.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _MSC_VER
#    include <crtdbg.h>
#    include <cstdlib>
#endif

using namespace std::chrono_literals;

namespace {
    void Check(bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    }

    // What reached the event system, written only from subscribers
    struct Events {
        std::vector<std::string> log; // "started <thread>", "failed <thread>: <error>", ...
        std::size_t jobsCompleted = 0;
        std::size_t jobsFailed = 0;
        std::size_t idleCompleted = 0;
        std::size_t idleFailed = 0;
        std::size_t offMainThread = 0;
        std::thread::id mainThread = std::this_thread::get_id();

        void Seen() {
            if (std::this_thread::get_id() != mainThread) ++offMainThread;
        }

        std::size_t Count(const std::string& prefix) const {
            std::size_t count = 0;
            for (const auto& line : log) count += line.rfind(prefix, 0) == 0 ? 1 : 0;
            return count;
        }

        std::size_t IndexOf(const std::string& line) const {
            for (std::size_t index = 0; index < log.size(); ++index) {
                if (log[index] == line) return index;
            }
            return log.size();
        }

        void Clear() {
            log.clear();
            jobsCompleted = jobsFailed = idleCompleted = idleFailed = 0;
        }
    } events;

    void Subscribe() {
        using gbe::EventSystem;
        EventSystem::SubscribeTyped<ThreadEventArgs>(EVENT_THREAD_STARTED, [](const ThreadEventArgs* args) {
            events.Seen();
            events.log.push_back("started " + args->threadName);
        });
        EventSystem::SubscribeTyped<ThreadEventArgs>(EVENT_THREAD_STOPPED, [](const ThreadEventArgs* args) {
            events.Seen();
            events.log.push_back("stopped " + args->threadName);
        });
        EventSystem::SubscribeTyped<ThreadEventArgs>(EVENT_THREAD_FAILED, [](const ThreadEventArgs* args) {
            events.Seen();
            events.log.push_back("failed " + args->threadName + ": " + args->error);
        });
        EventSystem::SubscribeTyped<JobEventArgs>(EVENT_JOB_COMPLETED, [](const JobEventArgs* args) {
            events.Seen();
            ++events.jobsCompleted;
            events.log.push_back("job " + args->jobName + " on " + args->threadName);
        });
        EventSystem::SubscribeTyped<JobEventArgs>(EVENT_JOB_FAILED, [](const JobEventArgs* args) {
            events.Seen();
            ++events.jobsFailed;
            events.log.push_back("job failed " + args->jobName + ": " + args->error);
        });
        EventSystem::SubscribeTyped<JobsIdleArgs>(EVENT_JOBS_IDLE, [](const JobsIdleArgs* args) {
            events.Seen();
            events.idleCompleted += args->completed;
            events.idleFailed += args->failed;
            events.log.push_back("idle");
        });
    }

    // Sleeps far longer than the test allows, so stopping it has to wake it
    class Sleeper : public WorkerThread {
    public:
        explicit Sleeper(std::atomic<int>& state, std::string name = "Sleeper")
            : WorkerThread(std::move(name)), m_State(state) {}
        ~Sleeper() override { Stop(); }
    protected:
        void Run(std::stop_token stopToken) override {
            m_State = 1;
            while (!SleepFor(stopToken, 60s)) {}
            m_State = 2;
        }
    private:
        std::atomic<int>& m_State;
    };

    class Thrower : public WorkerThread {
    public:
        Thrower() : WorkerThread("Thrower") {}
        ~Thrower() override { Stop(); }
    protected:
        void Run(std::stop_token) override { throw std::runtime_error("worker boom"); }
    };

    template <typename Condition>
    bool WaitUntil(Condition condition) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!condition()) {
            if (std::chrono::steady_clock::now() > deadline) return false;
            std::this_thread::sleep_for(1ms);
        }
        return true;
    }
}

int main() {
#ifdef _MSC_VER
    // A failed assertion prints and ends the run instead of leaving a dialog on screen
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif

    try {
        Subscribe();
        auto& threads = ThreadManager::GetInstance();
        const auto mainThread = std::this_thread::get_id();

        // Before Initialize, work runs on the caller
        auto early = threads.Submit("early", [] { return std::this_thread::get_id(); });
        Check(early.get() == mainThread, "work before Initialize did not run on the caller");
        threads.Submit("early wait", [&threads] { threads.WaitIdle(); }).get(); // must not wait for itself
        threads.PumpMainThread();
        Check(events.IndexOf("job early on (caller)") < events.log.size(), "no completion event for work run on the caller");
        events.Clear();

        threads.Initialize(4);
        Check(threads.IsInitialized() && threads.IsMainThread(), "not initialized on the main thread");
        Check(threads.GetJobThreadCount() == 4, "wrong job thread count");
        Check(events.log.empty(), "an event was dispatched before the pump");
        threads.PumpMainThread();
        Check(events.Count("started Job ") == 4, "expected four started events");
        events.Clear();

        // Results, off the main thread, with void and move-only work
        std::vector<std::future<int>> squares;
        std::atomic<int> onMain{ 0 };
        for (int i = 0; i < 200; ++i) {
            squares.push_back(threads.Submit("square", [i, mainThread, &onMain] {
                if (std::this_thread::get_id() == mainThread) ++onMain;
                return i * i;
            }));
        }
        std::atomic<bool> ranVoid{ false };
        auto nothing = threads.Submit("void", [&ranVoid] { ranVoid = true; });
        auto moved = threads.Submit("moved", [value = std::make_unique<int>(7)] { return *value; });
        long long total = 0;
        for (auto& square : squares) total += square.get();
        nothing.get();
        Check(total == 2646700, "wrong sum of job results");
        Check(ranVoid && moved.get() == 7, "void or move-only job failed");
        Check(onMain == 0, "a job ran on the main thread");
        threads.WaitIdle();
        Check(threads.GetPendingJobCount() == 0, "jobs pending after WaitIdle");
        threads.PumpMainThread();
        Check(events.jobsCompleted == 202 && events.jobsFailed == 0, "wrong number of completion events");
        Check(events.idleCompleted == 202 && events.idleFailed == 0, "idle events do not add up");
        Check(events.log.back() == "idle", "idle was not last");
        events.Clear();

        // All four job threads work at the same time
        std::atomic<int> arrived{ 0 };
        std::vector<std::future<bool>> meeting;
        for (int i = 0; i < 4; ++i) {
            meeting.push_back(threads.Submit("meet", [&arrived] {
                ++arrived;
                return WaitUntil([&arrived] { return arrived == 4; });
            }));
        }
        for (auto& met : meeting) Check(met.get(), "jobs did not run at the same time");
        threads.WaitIdle();
        threads.PumpMainThread();
        events.Clear();

        // A job that throws: the future carries it, an event reports it, the threads carry on
        auto bad = threads.Submit("bad", []() -> int { throw std::runtime_error("job boom"); });
        bool caught = false;
        try { bad.get(); }
        catch (const std::runtime_error& error) { caught = std::string(error.what()) == "job boom"; }
        Check(caught, "the future did not carry the exception");
        threads.Submit("ignored", [] { throw 5; }); // nobody waits for it
        threads.WaitIdle();
        threads.PumpMainThread();
        Check(events.jobsFailed == 2 && events.idleFailed == 2, "failures not reported");
        Check(events.IndexOf("job failed bad: job boom") < events.log.size(), "failure event lacks the message");
        Check(events.IndexOf("job failed ignored: unknown error") < events.log.size(), "unknown exception not reported");
        Check(threads.Submit("after", [] { return 1; }).get() == 1, "job threads stopped working after a failure");
        threads.WaitIdle();
        threads.PumpMainThread();
        events.Clear();

        // Posted work waits for the pump and runs on the main thread
        std::atomic<bool> posted{ false };
        std::thread::id postedOn;
        threads.Submit("post", [&] {
            threads.PostToMainThread([&] {
                postedOn = std::this_thread::get_id();
                posted = true;
            });
        }).get();
        Check(!posted, "posted work ran before the pump");
        threads.WaitIdle();
        threads.PumpMainThread();
        Check(posted && postedOn == mainThread, "posted work did not run on the main thread");

        // Work posted while pumping waits for the next pump
        int rounds = 0;
        threads.PostToMainThread([&] { threads.PostToMainThread([&] { ++rounds; }); });
        threads.PumpMainThread();
        Check(rounds == 0, "work posted during a pump ran in the same pump");
        threads.PumpMainThread();
        Check(rounds == 1, "work posted during a pump was lost");
        events.Clear();

        // A worker of our own: starts, is found, and stops promptly even while sleeping
        std::atomic<int> state{ 0 };
        Sleeper* sleeper = threads.CreateWorker<Sleeper>(state);
        Check(sleeper != nullptr, "worker not created");
        Check(threads.FindWorker("Sleeper") == sleeper, "worker not found");
        Check(threads.CreateWorker<Sleeper>(state) == nullptr, "a second worker took the same name");
        Check(!sleeper->Start(), "a running worker started again");
        Check(WaitUntil([&] { return state == 1; }), "worker never ran");
        const auto before = std::chrono::steady_clock::now();
        Check(threads.DestroyWorker("Sleeper"), "worker not destroyed");
        Check(std::chrono::steady_clock::now() - before < 2s, "stopping did not wake the sleeping worker");
        Check(state == 2 && threads.FindWorker("Sleeper") == nullptr, "worker did not finish");
        Check(!threads.DestroyWorker("Sleeper"), "destroyed twice");
        threads.PumpMainThread();
        Check(events.IndexOf("started Sleeper") < events.IndexOf("stopped Sleeper"), "wrong start and stop order");
        events.Clear();

        // A worker whose body throws, and starting it again
        Thrower* thrower = threads.CreateWorker<Thrower>();
        Check(thrower != nullptr, "throwing worker not created");
        Check(WaitUntil([&] { return !thrower->IsRunning(); }), "throwing worker still running");
        threads.PumpMainThread();
        Check(events.IndexOf("started Thrower") < events.IndexOf("failed Thrower: worker boom"), "failure not reported");
        Check(events.IndexOf("failed Thrower: worker boom") < events.IndexOf("stopped Thrower"), "no stopped event after the failure");
        Check(thrower->Start(), "finished worker did not start again");
        Check(WaitUntil([&] { return !thrower->IsRunning(); }), "restarted worker still running");
        threads.PumpMainThread();
        Check(events.Count("failed Thrower") == 2, "restarted worker did not run");
        Check(threads.DestroyWorker("Thrower"), "throwing worker not destroyed");

        // Calls that belong to the main thread, made from a job
        auto misuse = threads.Submit("misuse", [&] {
            threads.WaitIdle(); // would wait for itself
            const bool created = threads.CreateWorker<Sleeper>(state, "FromJob") != nullptr;
            const bool pumped = threads.PumpMainThread() > 0;
            return !created && !pumped && !threads.IsMainThread();
        });
        Check(misuse.get(), "a main-thread call worked from a job");

        // Many threads submitting at once
        std::atomic<int> counted{ 0 };
        std::vector<std::thread> submitters;
        for (int t = 0; t < 8; ++t) {
            submitters.emplace_back([&] {
                for (int i = 0; i < 500; ++i) threads.Submit("count", [&counted] { ++counted; });
            });
        }
        for (auto& submitter : submitters) submitter.join();
        threads.WaitIdle();
        Check(counted == 4000, "jobs lost under concurrent submission");
        threads.PumpMainThread();
        events.Clear();

        // Shutdown finishes what is queued, stops a running worker and delivers the events
        state = 0;
        Check(threads.CreateWorker<Sleeper>(state) != nullptr, "worker not created before shutdown");
        std::atomic<int> finished{ 0 };
        std::vector<std::future<void>> queued;
        for (int i = 0; i < 40; ++i) {
            queued.push_back(threads.Submit("slow", [&finished] {
                std::this_thread::sleep_for(2ms);
                ++finished;
            }));
        }
        bool lastPost = false;
        threads.PostToMainThread([&] { threads.PostToMainThread([&] { lastPost = true; }); });
        threads.Shutdown();
        Check(finished == 40, "queued jobs were dropped at shutdown");
        for (auto& future : queued) future.get();
        Check(state == 2, "worker still running after shutdown");
        Check(!threads.IsInitialized() && threads.GetJobThreadCount() == 0, "threads left after shutdown");
        Check(events.jobsCompleted == 40, "events not delivered at shutdown");
        Check(events.Count("stopped Job ") == 4 && events.Count("stopped Sleeper") == 1, "stop events not delivered");
        Check(lastPost, "posted work not run at shutdown");
        threads.Shutdown(); // a second call does nothing
        Check(threads.Submit("late", [] { return std::this_thread::get_id(); }).get() == mainThread,
            "work after shutdown did not run on the caller");
        threads.PumpMainThread();
        events.Clear();

        // It can be started again, with a default thread count
        for (int round = 0; round < 20; ++round) {
            threads.Initialize();
            Check(threads.GetJobThreadCount() >= 1 && threads.GetJobThreadCount() <= 8, "default thread count out of range");
            std::vector<std::future<int>> results;
            for (int i = 0; i < 20; ++i) results.push_back(threads.Submit("again", [i] { return i; }));
            threads.Shutdown();
            for (int i = 0; i < 20; ++i) Check(results[i].get() == i, "wrong result after restarting");
        }

        Check(events.offMainThread == 0, "an event reached a subscriber off the main thread");
    }
    catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << std::endl;
        return 1;
    }

    std::cout << "Thread manager tests passed" << std::endl;
    return 0;
}
