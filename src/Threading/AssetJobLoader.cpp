#include "AssetJobLoader.hpp"

#include <algorithm>
#include <iostream>

namespace {
    constexpr const char* kCancelled = "cancelled: the loader is shutting down";

    // Runs one half of a load. Returns why it failed; empty if it didn't.
    std::string Attempt(const std::function<void()>& half)
    {
        std::string error = "unknown error";
        try {
            half();
            return {};
        }
        catch (const std::exception& exception) {
            if (*exception.what()) error = exception.what();
        }
        catch (...) {
        }
        return error;
    }

    // While a commit runs, commits that call back into the loader must not run others
    struct FlagGuard {
        bool& flag;
        explicit FlagGuard(bool& value) : flag(value) { flag = true; }
        ~FlagGuard() { flag = false; }
    };
}

AssetJobLoader& AssetJobLoader::GetInstance()
{
    static AssetJobLoader instance;
    return instance;
}

// ---- Handing in loads ----

void AssetJobLoader::Enqueue(StatePtr state)
{
    {
        std::lock_guard lock(m_Mutex);
        if (m_ShuttingDown) {
            state->phase = Phase::Failed;
            state->error = kCancelled;
            return;
        }

        ++m_Outstanding;
        if (state->hasCommit && m_Uncommitted >= m_MaxUncommitted) {
            m_Backlog.push_back(std::move(state));
            return;
        }
        StartLocked(*state);
    }
    Submit(state);
}

void AssetJobLoader::Submit(const StatePtr& state)
{
    // Runs on the calling thread if there are no job threads, so this must not hold the mutex
    ThreadManager::GetInstance().Submit(state->type + " " + state->name, [this, state] { RunPrepare(state); });
}

// ---- Bookkeeping, with the mutex held ----

void AssetJobLoader::StartLocked(LoadState& state)
{
    state.phase = Phase::Preparing;
    ++m_Preparing;
    if (state.hasCommit) ++m_Uncommitted;
}

void AssetJobLoader::StartHeldBackLocked(FollowUp& next)
{
    while (!m_ShuttingDown && m_Uncommitted < m_MaxUncommitted && !m_Backlog.empty()) {
        StatePtr state = std::move(m_Backlog.front());
        m_Backlog.pop_front();
        if (state->phase != Phase::Waiting) continue; // a Wait started it already
        StartLocked(*state);
        next.toStart.push_back(std::move(state));
    }
}

void AssetJobLoader::FinishLocked(LoadState& state, std::string error, FollowUp& next)
{
    const bool failed = !error.empty();
    state.phase = failed ? Phase::Failed : Phase::Done;
    state.error = std::move(error);
    if (state.hasCommit) --m_Uncommitted;
    --m_Outstanding;
    ++(failed ? m_FailedSinceIdle : m_FinishedSinceIdle);

    // Without a commit it is only prepared so far: whoever takes the result says when the asset can be used
    if (failed || state.hasCommit) {
        next.eventName = failed ? EVENT_ASSET_LOAD_FAILED : EVENT_ASSET_LOAD_COMPLETED;
        next.event = std::make_unique<AssetLoadEventArgs>(state.type, state.name, state.error);
    }
    if (m_Outstanding == 0) {
        next.idle = std::make_unique<AssetLoadsIdleArgs>(m_FinishedSinceIdle, m_FailedSinceIdle);
        m_FinishedSinceIdle = 0;
        m_FailedSinceIdle = 0;
    }
    StartHeldBackLocked(next); // a place may be free now
}

void AssetJobLoader::Continue(FollowUp& next)
{
    ThreadManager& threads = ThreadManager::GetInstance();
    if (next.event) threads.QueueEvent(next.eventName, std::move(next.event));
    if (next.idle) threads.QueueEvent(EVENT_ASSET_LOADS_IDLE, std::move(next.idle));
    for (const StatePtr& state : next.toStart) Submit(state);
}

// ---- The job thread's half ----

void AssetJobLoader::RunPrepare(const StatePtr& state)
{
    // Shutdown is waiting for the preparations that are running; one that has not begun need not
    bool skip;
    {
        std::lock_guard lock(m_Mutex);
        skip = m_ShuttingDown;
    }

    std::string error = skip ? std::string(kCancelled) : Attempt(state->prepare);
    state->prepare = nullptr; // let go of what it captured

    FollowUp next;
    bool needsPump = false;
    {
        std::lock_guard lock(m_Mutex);
        --m_Preparing;
        if (m_ShuttingDown) {
            FinishLocked(*state, kCancelled, next);
            next = {}; // cancelled, not failed: there is nothing to tell anybody
        }
        else if (error.empty() && state->hasCommit) {
            state->phase = Phase::Prepared;
            m_Ready.push_back(state);
            needsPump = true;
        }
        else {
            FinishLocked(*state, std::move(error), next); // the result, if any, waits in the state for Ticket::Take
        }
    }
    m_Changed.notify_all();

    Continue(next);
    if (needsPump) PostPump();
}

// ---- The main thread's half ----

void AssetJobLoader::RunCommit(const StatePtr& state)
{
    // A commit may use the device context, or change what the frame that is being drawn uses
    ThreadManager::GetInstance().WaitFor(EngineThread::Render);

    std::string error = Attempt(state->commit);
    state->commit = nullptr;

    FollowUp next;
    {
        std::lock_guard lock(m_Mutex);
        FinishLocked(*state, std::move(error), next);
    }
    m_Changed.notify_all();
    Continue(next);
}

void AssetJobLoader::CommitFront(std::unique_lock<std::mutex>& lock)
{
    const StatePtr state = std::move(m_Ready.front());
    m_Ready.pop_front();

    lock.unlock();
    {
        FlagGuard pumping(m_Pumping);
        RunCommit(state);
    }
    lock.lock();
}

void AssetJobLoader::PostPump()
{
    if (m_PumpPosted.exchange(true)) return;

    ThreadManager::GetInstance().PostToMainThread("commit loaded assets", [this] {
        m_PumpPosted = false;
        std::chrono::microseconds budget;
        {
            std::lock_guard lock(m_Mutex);
            budget = m_FrameBudget;
        }
        Pump(budget);

        bool more;
        {
            std::lock_guard lock(m_Mutex);
            more = !m_Ready.empty();
        }
        if (more) PostPump(); // the budget ran out: the rest next frame
    });
}

std::size_t AssetJobLoader::Pump(std::chrono::microseconds budget)
{
    if (!ThreadManager::GetInstance().HasEngineAccess()) {
        std::cerr << "[AssetJobLoader] Pump ignored: not on the main thread" << std::endl;
        return 0;
    }
    if (m_Pumping) return 0;

    const auto begin = std::chrono::steady_clock::now();
    std::size_t committed = 0;
    std::unique_lock lock(m_Mutex);
    while (!m_Ready.empty()) {
        CommitFront(lock);
        ++committed;
        if (budget.count() > 0 && std::chrono::steady_clock::now() - begin >= budget) break;
    }
    return committed;
}

// ---- Waiting ----

bool AssetJobLoader::CanWaitHere(const std::string& what) const
{
    const char* reason = nullptr;
    if (ThreadManager::IsInsideJob()) reason = "a job";
    else if (ThreadManager::GetInstance().HasEngineAccess() && m_Pumping) reason = "a commit callback";
    if (!reason) return true;

    std::cerr << "[AssetJobLoader] Wait refused: " << reason << " cannot wait for " << what << std::endl;
    return false;
}

template <typename Condition>
void AssetJobLoader::CommitUntil(std::unique_lock<std::mutex>& lock, Condition isDone)
{
    const bool canCommit = ThreadManager::GetInstance().HasEngineAccess();
    while (!isDone()) {
        if (canCommit && !m_Ready.empty()) CommitFront(lock);
        else m_Changed.wait(lock);
    }
}

bool AssetJobLoader::WaitFor(const StatePtr& state)
{
    std::unique_lock lock(m_Mutex);
    if (state->IsDone()) return state->phase == Phase::Done; // nothing to wait for: fine anywhere
    if (!CanWaitHere(state->type + " '" + state->name + "'")) return false;

    // Held back by the limit: whoever waits for it needs it now
    if (state->phase == Phase::Waiting) {
        StartLocked(*state);
        lock.unlock();
        Submit(state);
        lock.lock();
    }

    CommitUntil(lock, [&state] { return state->IsDone(); });
    return state->phase == Phase::Done;
}

bool AssetJobLoader::WaitAll()
{
    if (!CanWaitHere("all loads")) return false;

    std::unique_lock lock(m_Mutex);
    CommitUntil(lock, [this] { return m_Outstanding == 0; });
    return true;
}

void AssetJobLoader::Shutdown()
{
    std::vector<StatePtr> dropped;
    {
        std::unique_lock lock(m_Mutex);
        m_ShuttingDown = true;

        // Not started, or prepared and waiting for a commit that will not come
        for (StatePtr& state : m_Backlog) {
            if (state->phase == Phase::Waiting) dropped.push_back(std::move(state));
        }
        m_Backlog.clear();
        m_Uncommitted -= m_Ready.size();
        for (StatePtr& state : m_Ready) dropped.push_back(std::move(state));
        m_Ready.clear();
        for (const StatePtr& state : dropped) {
            state->phase = Phase::Failed;
            state->error = kCancelled;
            --m_Outstanding;
        }

        // Preparations that are running finish by themselves; RunPrepare drops their results
        m_Changed.wait(lock, [this] { return m_Preparing == 0; });
        m_ShuttingDown = false;
        m_FinishedSinceIdle = 0;
        m_FailedSinceIdle = 0;
    }
    m_Changed.notify_all();

    // What the dropped loads captured is released here, outside the mutex (their tickets may live on)
    for (const StatePtr& state : dropped) {
        state->prepare = nullptr;
        state->commit = nullptr;
    }
}

// ---- Settings and numbers ----

bool AssetJobLoader::IsFinished(const LoadState& state) const
{
    std::lock_guard lock(m_Mutex);
    return state.IsDone();
}

bool AssetJobLoader::HasFailed(const LoadState& state) const
{
    std::lock_guard lock(m_Mutex);
    return state.phase == Phase::Failed;
}

std::string AssetJobLoader::GetError(const LoadState& state) const
{
    std::lock_guard lock(m_Mutex);
    return state.error;
}

AssetJobLoader::Stats AssetJobLoader::GetStats() const
{
    std::lock_guard lock(m_Mutex);
    Stats stats;
    stats.waiting = static_cast<std::size_t>(std::count_if(m_Backlog.begin(), m_Backlog.end(),
        [](const StatePtr& state) { return state->phase == Phase::Waiting; }));
    stats.preparing = m_Preparing;
    stats.awaitingCommit = m_Ready.size();
    stats.finished = m_FinishedSinceIdle;
    stats.failed = m_FailedSinceIdle;
    stats.total = m_Outstanding + m_FinishedSinceIdle + m_FailedSinceIdle;
    return stats;
}

void AssetJobLoader::SetMaxUncommitted(std::size_t count)
{
    FollowUp next;
    {
        std::lock_guard lock(m_Mutex);
        m_MaxUncommitted = std::max<std::size_t>(count, 1);
        StartHeldBackLocked(next);
    }
    Continue(next);
}

void AssetJobLoader::SetFrameBudget(std::chrono::microseconds budget)
{
    std::lock_guard lock(m_Mutex);
    m_FrameBudget = budget;
}
