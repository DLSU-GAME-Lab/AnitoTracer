#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <utility>

#include "ThreadManager.hpp"

// A thread that handles items one at a time, in the order they were pushed: a log file writer, a network sender, an
// audio stream that decodes the next block. Anything that must keep its order, or that owns something only one thread
// may use, belongs here instead of on the job threads, which run work side by side in no particular order.
//
//     auto* writer = ThreadManager::GetInstance().CreateWorker<QueueThread<LogLine>>("Log writer",
//         [file = std::ofstream("log.txt")](LogLine& line) mutable { file << line.text << '\n'; });
//     writer->Push({ "hello" });   // any thread; returns at once
//
// When it is asked to stop it handles what was already pushed and then ends. An item whose handler throws is reported as
// EVENT_JOB_FAILED (named after the thread) and the next one is handled.
template <typename T>
class QueueThread : public WorkerThread {
public:
    template <typename Handler>
    QueueThread(std::string name, Handler&& handler)
        : WorkerThread(std::move(name))
    {
        // Shared so that a handler that can only be moved (it owns the file, say) still fits in a std::function
        auto shared = std::make_shared<std::decay_t<Handler>>(std::forward<Handler>(handler));
        m_Handler = [shared](T& item) { (*shared)(item); };
    }

    // Any thread. False if the thread has ended or is ending, and the item is dropped.
    bool Push(T item)
    {
        {
            std::lock_guard lock(m_Mutex);
            if (m_Closed) return false;
            m_Items.push_back(std::move(item));
        }
        m_Available.notify_one();
        return true;
    }

    // Any thread: pushed and not yet taken up
    std::size_t GetPendingCount() const
    {
        std::lock_guard lock(m_Mutex);
        return m_Items.size();
    }

protected:
    void Run(std::stop_token stopToken) override
    {
        while (true) {
            std::unique_lock lock(m_Mutex);
            if (!m_Available.wait(lock, stopToken, [this] { return !m_Items.empty(); })) {
                m_Closed = true; // asked to stop with nothing left to do
                return;
            }
            T item = std::move(m_Items.front());
            m_Items.pop_front();
            lock.unlock();

            Handle(item);
        }
    }

private:
    void Handle(T& item)
    {
        std::string error;
        try {
            m_Handler(item);
            return;
        }
        catch (const std::exception& exception) {
            error = exception.what();
        }
        catch (...) {
            error = "unknown error";
        }
        ThreadManager::GetInstance().QueueEvent(EVENT_JOB_FAILED, std::make_unique<JobEventArgs>(GetName(), GetName(), std::move(error)));
    }

    std::function<void(T&)> m_Handler;
    mutable std::mutex m_Mutex;
    std::condition_variable_any m_Available;
    std::deque<T> m_Items;
    bool m_Closed = false;
};
