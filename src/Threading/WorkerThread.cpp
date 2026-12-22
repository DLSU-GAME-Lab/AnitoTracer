#include "WorkerThread.hpp"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <system_error>
#include <utility>

#ifdef _WIN32
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
#endif

#include "ThreadManager.hpp"

namespace {
    void NameCurrentThread(const std::string& name)
    {
#ifdef _WIN32
        const std::wstring wide(name.begin(), name.end());
        SetThreadDescription(GetCurrentThread(), wide.c_str());
#else
        (void)name;
#endif
    }
}

WorkerThread::WorkerThread(std::string name)
    : m_Name(std::move(name))
{
}

bool WorkerThread::Start()
{
    m_Running = true;
    // Queued before the thread exists, so it is delivered before anything the thread raises
    ThreadManager::GetInstance().QueueEvent(EVENT_THREAD_STARTED, std::make_unique<ThreadEventArgs>(m_Name));
    try {
        m_Thread = std::jthread([this](std::stop_token stopToken) { ThreadMain(std::move(stopToken)); });
    }
    catch (const std::system_error& error) {
        m_Running = false;
        ReportFailure(error.what());
        return false;
    }
    return true;
}

void WorkerThread::Stop()
{
    RequestStop();
    if (m_Thread.joinable()) m_Thread.join();
}

bool WorkerThread::SleepFor(std::stop_token stopToken, std::chrono::milliseconds duration)
{
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    wake.wait_for(lock, stopToken, duration, [] { return false; });
    return stopToken.stop_requested();
}

void WorkerThread::ThreadMain(std::stop_token stopToken)
{
    NameCurrentThread(m_Name);

    try {
        Run(std::move(stopToken));
    }
    catch (const std::exception& error) {
        ReportFailure(error.what());
    }
    catch (...) {
        ReportFailure("unknown error");
    }

    ThreadManager::GetInstance().QueueEvent(EVENT_THREAD_STOPPED, std::make_unique<ThreadEventArgs>(m_Name));
    m_Running = false;
}

void WorkerThread::ReportFailure(const std::string& error)
{
    ThreadManager::GetInstance().QueueEvent(EVENT_THREAD_FAILED, std::make_unique<ThreadEventArgs>(m_Name, error));
}
