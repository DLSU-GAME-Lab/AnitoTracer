#pragma once

#include <cstddef>
#include <string>
#include <utility>

#include "EventSystem.hpp"

// Payloads of the threading events in EventDefines.hpp.
// ThreadManager raises them from whichever thread it happens on and delivers them on the main thread.

// EVENT_THREAD_STARTED, EVENT_THREAD_STOPPED, EVENT_THREAD_FAILED
struct ThreadEventArgs : public gbe::EventArgs {
    std::string threadName;
    std::string error; // EVENT_THREAD_FAILED only

    explicit ThreadEventArgs(std::string name, std::string errorMessage = {})
        : threadName(std::move(name)), error(std::move(errorMessage)) {
    }
};

// EVENT_JOB_COMPLETED, EVENT_JOB_FAILED
struct JobEventArgs : public gbe::EventArgs {
    std::string jobName;
    std::string threadName; // the thread that ran the job
    std::string error;      // EVENT_JOB_FAILED only

    JobEventArgs(std::string job, std::string thread, std::string errorMessage = {})
        : jobName(std::move(job)), threadName(std::move(thread)), error(std::move(errorMessage)) {
    }
};

// EVENT_JOBS_IDLE: no job is queued or running any more
struct JobsIdleArgs : public gbe::EventArgs {
    std::size_t completed; // jobs that succeeded since the previous EVENT_JOBS_IDLE
    std::size_t failed;

    JobsIdleArgs(std::size_t completedJobs, std::size_t failedJobs)
        : completed(completedJobs), failed(failedJobs) {
    }
};
