#include "AssetJobLoader.hpp"

#include <algorithm>
#include <iostream>

#include "Args/AssetLoadEventArgs.hpp"

AssetJobLoader& AssetJobLoader::GetInstance()
{
    static AssetJobLoader instance;
    return instance;
}

bool AssetJobLoader::OnMainThread() const
{
    // Before Initialize and after Shutdown there is no job thread, so the caller is the only thread there is
    const ThreadManager& threads = ThreadManager::GetInstance();
    return !threads.IsInitialized() || threads.IsMainThread();
}

// ---- Handing in loads ----

void AssetJobLoader::Enqueue(std::shared_ptr<LoadState> state)
{
    bool start = false;
    {
        std::lock_guard lock(m_Mutex);
        if (m_ShuttingDown) {
            state->phase = Phase::Failed;
            state->error = "cancelled: the loader is shutting down";
            state->prepare = nullptr;
            state->commit = nullptr;
            return;
        }

        ++m_Outstanding;
        if (state->hasCommit) {
            if (m_Uncommitted >= m_MaxUncommitted) {
                state->phase = Phase::Waiting;
                m_Backlog.push_back(state);
                ++m_Waiting;
                return;
            }
            ++m_Uncommitted;
        }
        state->phase = Phase::Preparing;
        ++m_Preparing;
        start = true;
    }

    if (start) Submit(state);
}

void AssetJobLoader::Submit(const std::shared_ptr<LoadState>& state)
{
    // Runs on the calling thread if there are no job threads, so this must not hold the mutex
    ThreadManager::GetInstance().Submit(state->name, [this, state] { RunPrepare(state); });
}

// ---- The job thread's half ----

void AssetJobLoader::RunPrepare(const std::shared_ptr<LoadState>& state)
{
    // Shutdown is waiting for the preparations that are running; one that has not begun need not
    bool skip;
    {
        std::lock_guard lock(m_Mutex);
        skip = m_ShuttingDown;
    }

    std::string error;
    if (!skip) {
        try {
            state->prepare();
        }
        catch (const std::exception& exception) {
            error = exception.what();
            if (error.empty()) error = "unknown error";
        }
        catch (...) {
            error = "unknown error";
        }
    }
    state->prepare = nullptr; // let go of what it captured

    std::vector<std::shared_ptr<LoadState>> toStart;
    bool idle = false;
    std::size_t loaded = 0;
    std::size_t failed = 0;
    bool needsPump = false;
    bool cancelled = false;
    {
        std::lock_guard lock(m_Mutex);
        --m_Preparing;
        if (!error.empty()) {
            state->error = error;
            FinishLocked(*state, Phase::Failed, toStart);
        }
        else if (m_ShuttingDown) {
            cancelled = true;
            state->error = "cancelled: the loader is shutting down";
            FinishLocked(*state, Phase::Failed, toStart);
        }
        else if (state->hasCommit) {
            state->phase = Phase::Prepared;
            m_Ready.push_back(state);
            needsPump = true;
        }
        else {
            FinishLocked(*state, Phase::Done, toStart); // the result waits in the state for Ticket::Take
        }
        idle = m_Outstanding == 0;
        if (idle) { loaded = m_FinishedSinceIdle; failed = m_FailedSinceIdle; m_FinishedSinceIdle = 0; m_FailedSinceIdle = 0; }
    }
    m_Changed.notify_all();

    if (!error.empty() && !cancelled) {
        ThreadManager::GetInstance().QueueEvent(EVENT_ASSET_LOAD_FAILED, std::make_unique<AssetLoadEventArgs>(state->name, error));
    }
    AfterFinish(toStart, idle, loaded, failed);
    if (needsPump) PostPump();
}

// ---- The main thread's half ----

void AssetJobLoader::RunCommit(const std::shared_ptr<LoadState>& state)
{
    std::string error;
    try {
        state->commit();
    }
    catch (const std::exception& exception) {
        error = exception.what();
        if (error.empty()) error = "unknown error";
    }
    catch (...) {
        error = "unknown error";
    }
    state->commit = nullptr;

    std::vector<std::shared_ptr<LoadState>> toStart;
    bool idle = false;
    std::size_t loaded = 0;
    std::size_t failed = 0;
    {
        std::lock_guard lock(m_Mutex);
        if (!error.empty()) state->error = error;
        FinishLocked(*state, error.empty() ? Phase::Done : Phase::Failed, toStart);
        idle = m_Outstanding == 0;
        if (idle) { loaded = m_FinishedSinceIdle; failed = m_FailedSinceIdle; m_FinishedSinceIdle = 0; m_FailedSinceIdle = 0; }
    }
    m_Changed.notify_all();

    if (!error.empty()) {
        ThreadManager::GetInstance().QueueEvent(EVENT_ASSET_LOAD_FAILED, std::make_unique<AssetLoadEventArgs>(state->name, error));
    }
    AfterFinish(toStart, idle, loaded, failed);
}

void AssetJobLoader::FinishLocked(LoadState& state, Phase phase, std::vector<std::shared_ptr<LoadState>>& toStart)
{
    state.phase = phase;
    if (state.hasCommit && m_Uncommitted > 0) --m_Uncommitted;
    if (m_Outstanding > 0) --m_Outstanding;
    ++(phase == Phase::Done ? m_FinishedSinceIdle : m_FailedSinceIdle);

    // A slot is free: the loads that were held back go on, oldest first
    while (!m_ShuttingDown && m_Uncommitted < m_MaxUncommitted && !m_Backlog.empty()) {
        std::shared_ptr<LoadState> next = std::move(m_Backlog.front());
        m_Backlog.pop_front();
        if (next->phase != Phase::Waiting) continue; // a Wait started it already
        --m_Waiting;
        next->phase = Phase::Preparing;
        ++m_Preparing;
        ++m_Uncommitted;
        toStart.push_back(std::move(next));
    }
}

void AssetJobLoader::AfterFinish(std::vector<std::shared_ptr<LoadState>>& toStart, bool idle, std::size_t loaded, std::size_t failed)
{
    for (const auto& next : toStart) Submit(next);
    if (idle) {
        ThreadManager::GetInstance().QueueEvent(EVENT_ASSET_LOADS_IDLE, std::make_unique<AssetLoadsIdleArgs>(loaded, failed));
    }
}

void AssetJobLoader::PostPump()
{
    if (m_PumpPosted.exchange(true)) return;

    ThreadManager::GetInstance().PostToMainThread([this] {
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
    if (!OnMainThread()) {
        std::cerr << "[AssetJobLoader] Pump ignored: not on the main thread" << std::endl;
        return 0;
    }
    if (m_Pumping) return 0;
    m_Pumping = true;
    struct Reset { bool& flag; ~Reset() { flag = false; } } reset{ m_Pumping };

    const auto begin = std::chrono::steady_clock::now();
    std::size_t committed = 0;
    while (true) {
        std::shared_ptr<LoadState> next;
        {
            std::lock_guard lock(m_Mutex);
            if (m_Ready.empty()) break;
            next = std::move(m_Ready.front());
            m_Ready.pop_front();
        }
        RunCommit(next);
        ++committed;
        if (budget.count() > 0 && std::chrono::steady_clock::now() - begin >= budget) break;
    }
    return committed;
}

// ---- Waiting ----

bool AssetJobLoader::IsFinished(const LoadState& state) const
{
    std::lock_guard lock(m_Mutex);
    return state.phase == Phase::Done || state.phase == Phase::Failed;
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

bool AssetJobLoader::WaitFor(const std::shared_ptr<LoadState>& state)
{
    if (ThreadManager::IsInsideJob()) {
        std::cerr << "[AssetJobLoader] Wait refused: a job cannot wait for a load ('" << state->name << "')" << std::endl;
        return false;
    }
    const bool canCommit = OnMainThread();
    if (canCommit && m_Pumping) {
        std::cerr << "[AssetJobLoader] Wait refused: a commit callback cannot wait for a load ('" << state->name << "')" << std::endl;
        return false;
    }

    std::unique_lock lock(m_Mutex);

    // Held back by the limit: whoever waits for it needs it now
    if (state->phase == Phase::Waiting) {
        state->phase = Phase::Preparing;
        --m_Waiting;
        ++m_Preparing;
        ++m_Uncommitted;
        lock.unlock();
        Submit(state);
        lock.lock();
    }

    while (state->phase != Phase::Done && state->phase != Phase::Failed) {
        if (canCommit && !m_Ready.empty()) {
            std::shared_ptr<LoadState> next = std::move(m_Ready.front());
            m_Ready.pop_front();
            lock.unlock();
            {
                m_Pumping = true;
                struct Reset { bool& flag; ~Reset() { flag = false; } } reset{ m_Pumping };
                RunCommit(next);
            }
            lock.lock();
            continue;
        }
        m_Changed.wait(lock);
    }
    return state->phase == Phase::Done;
}

bool AssetJobLoader::WaitAll()
{
    if (ThreadManager::IsInsideJob()) {
        std::cerr << "[AssetJobLoader] WaitAll refused: a job cannot wait for the loads" << std::endl;
        return false;
    }
    const bool canCommit = OnMainThread();
    if (canCommit && m_Pumping) {
        std::cerr << "[AssetJobLoader] WaitAll refused: a commit callback cannot wait for the loads" << std::endl;
        return false;
    }

    std::unique_lock lock(m_Mutex);
    while (m_Outstanding > 0) {
        if (canCommit && !m_Ready.empty()) {
            std::shared_ptr<LoadState> next = std::move(m_Ready.front());
            m_Ready.pop_front();
            lock.unlock();
            {
                m_Pumping = true;
                struct Reset { bool& flag; ~Reset() { flag = false; } } reset{ m_Pumping };
                RunCommit(next);
            }
            lock.lock();
            continue;
        }
        m_Changed.wait(lock);
    }
    return true;
}

void AssetJobLoader::Shutdown()
{
    std::vector<std::shared_ptr<LoadState>> dropped;
    {
        std::unique_lock lock(m_Mutex);
        m_ShuttingDown = true;

        // Not started, or prepared and waiting for a commit that will not come
        auto cancel = [&](std::shared_ptr<LoadState>& state) {
            state->phase = Phase::Failed;
            state->error = "cancelled: the loader is shutting down";
            state->prepare = nullptr;
            state->commit = nullptr;
            if (state->hasCommit && m_Uncommitted > 0) --m_Uncommitted;
            if (m_Outstanding > 0) --m_Outstanding;
            dropped.push_back(std::move(state));
        };
        for (auto& state : m_Backlog) {
            if (state && state->phase == Phase::Waiting) { --m_Waiting; cancel(state); }
        }
        m_Backlog.clear();
        for (auto& state : m_Ready) cancel(state);
        m_Ready.clear();

        // Preparations that are running finish by themselves; RunPrepare drops their results
        m_Changed.wait(lock, [this] { return m_Preparing == 0; });
        m_ShuttingDown = false;
        m_FinishedSinceIdle = 0;
        m_FailedSinceIdle = 0;
    }
    m_Changed.notify_all();
    dropped.clear(); // what the dropped loads captured is released here, outside the mutex
}

// ---- Settings and numbers ----

AssetJobLoader::Stats AssetJobLoader::GetStats() const
{
    std::lock_guard lock(m_Mutex);
    Stats stats;
    stats.waiting = m_Waiting;
    stats.preparing = m_Preparing;
    stats.awaitingCommit = m_Ready.size();
    stats.finished = m_FinishedSinceIdle;
    stats.failed = m_FailedSinceIdle;
    return stats;
}

void AssetJobLoader::SetMaxUncommitted(std::size_t count)
{
    std::vector<std::shared_ptr<LoadState>> toStart;
    {
        std::lock_guard lock(m_Mutex);
        m_MaxUncommitted = std::max<std::size_t>(count, 1);
        while (!m_ShuttingDown && m_Uncommitted < m_MaxUncommitted && !m_Backlog.empty()) {
            std::shared_ptr<LoadState> next = std::move(m_Backlog.front());
            m_Backlog.pop_front();
            if (next->phase != Phase::Waiting) continue;
            --m_Waiting;
            next->phase = Phase::Preparing;
            ++m_Preparing;
            ++m_Uncommitted;
            toStart.push_back(std::move(next));
        }
    }
    for (const auto& next : toStart) Submit(next);
}

void AssetJobLoader::SetFrameBudget(std::chrono::microseconds budget)
{
    std::lock_guard lock(m_Mutex);
    m_FrameBudget = budget;
}
