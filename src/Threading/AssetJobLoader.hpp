#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "Args/AssetLoadEventArgs.hpp"
#include "ThreadManager.hpp"

// Loads assets on the job threads without making the engine wait for each one in turn. This is the machinery: a new kind
// of asset usually derives from AsyncAssetLoader, which uses it (see readme.md). Use it directly for data that is part of
// another asset (a model's textures) or that is no asset at all (a scene file).
//
// Every load has two halves:
//
//   prepare  runs on a job thread. Everything slow and thread safe goes here: reading the file, decoding it,
//            converting it. It must not touch engine objects, the render device or the immediate context
//            (see the rules in ThreadManager.hpp), and it must not wait for another load.
//   commit   runs on the main thread, once prepare has finished, with what prepare returned. Creating the GPU
//            resource, filling a cache and registering the asset go here. It must be quick and must not wait
//            for another load.
//
// A texture, with the loader as AssetJobLoader::GetInstance():
//
//     auto decoded = loader.Load(ASSETTYPE_TEXTURE, "rock.png",
//         [path] { return DecodeImage(path); },                    // job thread
//         [this, key](DecodedImage&& image) { m_Textures[key] = Upload(image); }); // main thread
//     ...
//     decoded.Wait();   // main thread: returns once the commit has run
//
// A load whose result isn't committed anywhere, but taken by whoever needs it, leaves the commit out and uses Ticket::Take.
//
// Committing happens on the main thread when it asks for it:
//   - Wait and WaitAll commit the loads that are ready while they wait, so waiting is never idle;
//   - otherwise ThreadManager::PumpMainThread, once per frame, commits them within a time budget.
//
// To bound memory, at most MaxUncommitted loads with a commit callback are started and not yet committed.
// The rest wait their turn, in the order they were handed in, and a Wait on one starts it at once.
// Loads without a commit callback start at once, since only their consumer knows when they are used up.
//
// Failures (an exception from prepare or commit) never reach the engine as exceptions: the ticket reports
// them and EVENT_ASSET_LOAD_FAILED is raised. A commit that ran raises EVENT_ASSET_LOAD_COMPLETED.
class AssetJobLoader {
public:
    struct Stats {
        std::size_t waiting = 0;        // held back by MaxUncommitted
        std::size_t preparing = 0;      // handed to the job threads (queued there or running)
        std::size_t awaitingCommit = 0; // prepared, the commit has not run yet
        std::size_t finished = 0;       // committed (or prepared, without a commit), since nothing was outstanding last
        std::size_t failed = 0;         // since nothing was outstanding last
        std::size_t total = 0;          // all of the above: (finished + failed) / total is the progress
    };

private:
    enum class Phase { Waiting, Preparing, Prepared, Done, Failed };

    // What the loader needs to know about a load, whatever it returns
    struct LoadState {
        std::string type;
        std::string name;
        std::function<void()> prepare; // job thread: runs the user's prepare, keeps the result in the typed state
        std::function<void()> commit;  // main thread: empty for loads that are taken
        Phase phase = Phase::Waiting;  // guarded by the loader's mutex
        bool hasCommit = false;
        std::string error;

        bool IsDone() const { return phase == Phase::Done || phase == Phase::Failed; }
    };
    using StatePtr = std::shared_ptr<LoadState>;

    // What finishing a load leaves to be done once the mutex is released, in this order
    struct FollowUp {
        const char* eventName = nullptr;
        std::unique_ptr<AssetLoadEventArgs> event;
        std::unique_ptr<AssetLoadsIdleArgs> idle;
        std::vector<StatePtr> toStart;
    };

    template <typename T>
    struct TypedState : LoadState {
        std::optional<std::conditional_t<std::is_void_v<T>, std::monostate, T>> result;
    };

public:
    // Handle to one load. Copies share it. Keeping it is optional: a load with a commit callback finishes by itself.
    template <typename T>
    class Ticket {
    public:
        Ticket() = default;

        bool IsValid() const { return m_State != nullptr; }
        // Committed (or, without a commit callback, prepared) or failed
        bool IsDone() const { return m_State && GetInstance().IsFinished(*m_State); }
        bool HasFailed() const { return m_State && GetInstance().HasFailed(*m_State); }
        std::string GetError() const { return m_State ? GetInstance().GetError(*m_State) : std::string(); }

        // Waits until the load is done, committing whatever else is ready meanwhile (main thread). False if it failed,
        // or if it isn't done and can't be waited for here (inside a job or a commit).
        bool Wait() const { return m_State && GetInstance().WaitFor(m_State); }

        // Wait, then hands over what prepare returned. For loads without a commit callback; once. Throws if the load failed.
        T Take()
        {
            if (!m_State) throw std::logic_error("AssetJobLoader: Take on an empty ticket");
            if (m_State->hasCommit) throw std::logic_error("AssetJobLoader: Take on a load that has a commit callback");
            if (!Wait()) throw std::runtime_error(HasFailed() ? GetError() : "not loaded yet, and it can't be waited for here");
            if constexpr (!std::is_void_v<T>) {
                if (!m_State->result) throw std::logic_error("AssetJobLoader: the result was already taken");
                T value = std::move(*m_State->result);
                m_State->result.reset();
                return value;
            }
        }

    private:
        friend class AssetJobLoader;
        explicit Ticket(std::shared_ptr<TypedState<T>> state) : m_State(std::move(state)) {}

        std::shared_ptr<TypedState<T>> m_State;
    };

    static AssetJobLoader& GetInstance();

    // ---- Handing in loads (callable from any thread, including from a prepare) ----

    // type (ASSETTYPE_MODEL, "scene file", ...) and name (its path) are what the events and messages call it.

    // prepare returns the asset's data; it is kept for Ticket::Take.
    template <typename Prepare>
    Ticket<std::invoke_result_t<std::decay_t<Prepare>&>> Load(std::string type, std::string name, Prepare&& prepare);

    // commit is called on the main thread with prepare's result (moved: take what you need from it).
    template <typename Prepare, typename Commit>
    Ticket<std::invoke_result_t<std::decay_t<Prepare>&>> Load(std::string type, std::string name, Prepare&& prepare, Commit&& commit);

    // ---- Main thread ----

    // Commits the loads that are ready, for at most the budget (0 = all of them). Returns how many it committed.
    std::size_t Pump(std::chrono::microseconds budget = std::chrono::microseconds::zero());

    // Waits until nothing is waiting, being prepared or waiting for its commit, committing as it goes.
    bool WaitAll();

    // Cancels what has not started, drops what is prepared but not committed, and waits for the preparations in
    // progress. Call before ThreadManager::Shutdown, while what the commits touch is still alive.
    void Shutdown();

    // ---- Any thread ----

    Stats GetStats() const;

    // How many loads with a commit callback may be started and uncommitted at once. At least 1; default 16.
    void SetMaxUncommitted(std::size_t count);
    // How long the once-per-frame commit may take. Default 8 ms; 0 = no limit.
    void SetFrameBudget(std::chrono::microseconds budget);

private:
    AssetJobLoader() = default;
    AssetJobLoader(const AssetJobLoader&) = delete;
    AssetJobLoader& operator=(const AssetJobLoader&) = delete;

    template <typename Result, typename Prepare>
    std::shared_ptr<TypedState<Result>> MakeState(std::string type, std::string name, Prepare&& prepare);

    void Enqueue(StatePtr state);
    void Submit(const StatePtr& state);
    void RunPrepare(const StatePtr& state);
    void RunCommit(const StatePtr& state);
    void Continue(FollowUp& next);
    void PostPump();

    bool WaitFor(const StatePtr& state);
    bool CanWaitHere(const std::string& what) const;

    // With the mutex held
    void StartLocked(LoadState& state);                            // to be followed by Submit
    void StartHeldBackLocked(FollowUp& next);                      // as many as the limit allows, oldest first
    void FinishLocked(LoadState& state, std::string error, FollowUp& next); // no error: it is loaded
    // Releases the lock while the commit runs. m_Ready must not be empty.
    void CommitFront(std::unique_lock<std::mutex>& lock);
    // Waits until isDone (called with the lock held), committing what is ready meanwhile if this is the main thread
    template <typename Condition>
    void CommitUntil(std::unique_lock<std::mutex>& lock, Condition isDone);

    bool IsFinished(const LoadState& state) const;
    bool HasFailed(const LoadState& state) const;
    std::string GetError(const LoadState& state) const;

    mutable std::mutex m_Mutex;
    std::condition_variable m_Changed;
    std::deque<StatePtr> m_Backlog;  // may hold loads that were started by a Wait since: skipped
    std::deque<StatePtr> m_Ready;    // prepared, with a commit callback, in the order they finished
    std::size_t m_Outstanding = 0;   // handed in and not yet done
    std::size_t m_Preparing = 0;
    std::size_t m_Uncommitted = 0;   // started, with a commit callback, not yet committed
    std::size_t m_MaxUncommitted = 16;
    std::size_t m_FinishedSinceIdle = 0;
    std::size_t m_FailedSinceIdle = 0;
    bool m_ShuttingDown = false;
    std::chrono::microseconds m_FrameBudget{ 8000 };

    std::atomic<bool> m_PumpPosted{ false };
    bool m_Pumping = false; // main thread only: a commit callback that calls Pump or Wait must not recurse
};

// ---------------------------------------------------------------------------------------------------------------

template <typename Result, typename Prepare>
std::shared_ptr<AssetJobLoader::TypedState<Result>> AssetJobLoader::MakeState(std::string type, std::string name, Prepare&& prepare)
{
    auto state = std::make_shared<TypedState<Result>>();
    state->type = std::move(type);
    state->name = std::move(name);

    // Shared so that a prepare that can only be moved still fits in a std::function. The lambda points at the state
    // instead of owning it: the loader and the tickets own it, and a loop of owners would never be freed.
    auto work = std::make_shared<std::decay_t<Prepare>>(std::forward<Prepare>(prepare));
    TypedState<Result>* typed = state.get();
    state->prepare = [work, typed] {
        if constexpr (std::is_void_v<Result>) {
            (*work)();
            typed->result.emplace();
        }
        else {
            typed->result.emplace((*work)());
        }
    };
    return state;
}

template <typename Prepare>
AssetJobLoader::Ticket<std::invoke_result_t<std::decay_t<Prepare>&>>
AssetJobLoader::Load(std::string type, std::string name, Prepare&& prepare)
{
    using Result = std::invoke_result_t<std::decay_t<Prepare>&>;

    auto state = MakeState<Result>(std::move(type), std::move(name), std::forward<Prepare>(prepare));
    Ticket<Result> ticket(state);
    Enqueue(std::move(state));
    return ticket;
}

template <typename Prepare, typename Commit>
AssetJobLoader::Ticket<std::invoke_result_t<std::decay_t<Prepare>&>>
AssetJobLoader::Load(std::string type, std::string name, Prepare&& prepare, Commit&& commit)
{
    using Result = std::invoke_result_t<std::decay_t<Prepare>&>;

    auto state = MakeState<Result>(std::move(type), std::move(name), std::forward<Prepare>(prepare));
    auto callback = std::make_shared<std::decay_t<Commit>>(std::forward<Commit>(commit));
    TypedState<Result>* typed = state.get();
    state->hasCommit = true;
    state->commit = [callback, typed] {
        if constexpr (std::is_void_v<Result>) {
            (*callback)();
        }
        else {
            (*callback)(std::move(*typed->result));
        }
    };

    Ticket<Result> ticket(state);
    Enqueue(std::move(state));
    return ticket;
}
