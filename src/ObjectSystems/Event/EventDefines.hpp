#pragma once

#define EVENT_ON_APP_INITIALIZE "ONAPPINITIALIZE"
#define EVENT_ON_APP_RUN "ONAPPRUN"
#define EVENT_ON_APP_PLAY "ONAPPPLAY"
#define EVENT_ON_APP_STOPPLAY "ONAPPSTOPPLAY"

#define EVENT_RENDER_START "ONRENDERSTART"
#define EVENT_RENDER_END "ONRENDEREND"
#define EVENT_RENDER_CHANGE "ONRENDERCHANGE"

#define EVENT_ONSCENELOAD "ONSCENELOAD"
#define EVENT_ONSCENEUNLOAD "ONSCENEUNLOAD"
#define EVENT_ONOBJECTCREATED "ONOBJECTCREATED"
#define EVENT_ONOBJECTDESTROYED "ONOBJECTDESTROYED"

// Threading. Raised by ThreadManager and always delivered on the main thread (ThreadManager::PumpMainThread).
// Argument types are in Args/ThreadEventArgs.hpp
#define EVENT_THREAD_STARTED "ONTHREADSTARTED"   // ThreadEventArgs
#define EVENT_THREAD_STOPPED "ONTHREADSTOPPED"   // ThreadEventArgs: its body has returned or thrown
#define EVENT_THREAD_FAILED "ONTHREADFAILED"     // ThreadEventArgs: an exception ended the thread, or it couldn't be created
#define EVENT_JOB_COMPLETED "ONJOBCOMPLETED"     // JobEventArgs
#define EVENT_JOB_FAILED "ONJOBFAILED"           // JobEventArgs: the job threw
#define EVENT_JOBS_IDLE "ONJOBSIDLE"             // JobsIdleArgs: the last queued job has finished

// Asset loading. Raised by AssetJobLoader and delivered on the main thread like the threading events.
// Argument types are in Args/AssetLoadEventArgs.hpp
#define EVENT_ASSET_LOAD_FAILED "ONASSETLOADFAILED"  // AssetLoadEventArgs: preparing or committing an asset threw
#define EVENT_ASSET_LOADS_IDLE "ONASSETLOADSIDLE"    // AssetLoadsIdleArgs: every asset handed to the loader is committed