#include "WorkerThread.hpp"

#include <condition_variable>
#include <iostream>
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
    // The worker whose thread is executing, so a worker that stops itself doesn't wait for itself
    thread_local const WorkerThread* t_CurrentWorker = nullptr;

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

WorkerThread::~WorkerThread()
{
    if (m_Running) {
        std::cerr << "[Threading] '" << m_Name << "' destroyed while running; its destructor must call Stop()" << std::endl;
    }
    Stop();
}

bool WorkerThread::Start()
{
    if (m_Running) return false;
    if (m_Thread.joinable()) m_Thread.join(); // an earlier run that has returned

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

void WorkerThread::RequestStop()
{
    m_Thread.request_stop();
}

void WorkerThread::Stop()
{
    RequestStop();
    if (t_CurrentWorker != this && m_Thread.joinable()) m_Thread.join();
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
    t_CurrentWorker = this;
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
