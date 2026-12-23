#pragma once

#define EVENT_ON_APP_INITIALIZE "ONAPPINITIALIZE"
#define EVENT_ON_APP_RUN "ONAPPRUN"
#define EVENT_ON_APP_PLAY "ONAPPPLAY"
#define EVENT_ON_APP_STOPPLAY "ONAPPSTOPPLAY"

#define EVENT_RENDER_START "ONRENDERSTART" // the main thread begins to put a frame together for the Render thread
#define EVENT_RENDER_END "ONRENDEREND"     // it has handed it over. EVENT_FRAME_RENDERED says when it is drawn
#define EVENT_RENDER_CHANGE "ONRENDERCHANGE"

#define EVENT_ONSCENELOAD "ONSCENELOAD"
#define EVENT_ONSCENEUNLOAD "ONSCENEUNLOAD"
#define EVENT_ONOBJECTCREATED "ONOBJECTCREATED"
#define EVENT_ONOBJECTDESTROYED "ONOBJECTDESTROYED"

// Any of these events, and your own, may be dispatched from any thread: without the engine access (ThreadManager)
// EventSystem::DispatchTo queues the event, and its subscribers run on the main thread. See src/Threading/readme.md

// Threading. Raised by ThreadManager and always delivered on the main thread (ThreadManager::PumpMainThread).
// Argument types are in Args/ThreadEventArgs.hpp
#define EVENT_THREAD_STARTED "ONTHREADSTARTED"   // ThreadEventArgs
#define EVENT_THREAD_STOPPED "ONTHREADSTOPPED"   // ThreadEventArgs: its body has returned or thrown
#define EVENT_THREAD_FAILED "ONTHREADFAILED"     // ThreadEventArgs: an exception ended the thread, or it couldn't be created
#define EVENT_JOB_COMPLETED "ONJOBCOMPLETED"     // JobEventArgs
#define EVENT_JOB_FAILED "ONJOBFAILED"           // JobEventArgs: the job, work posted to an engine thread or a QueueThread's item threw
#define EVENT_JOBS_IDLE "ONJOBSIDLE"             // JobsIdleArgs: the last queued job has finished

// The engine threads' parts of a frame, delivered on the main thread in the next one. Argument type is in Args/FrameEventArgs.hpp
#define EVENT_FRAME_RENDERED "ONFRAMERENDERED"   // FrameEventArgs: the Render thread has drawn a frame and shown it
#define EVENT_UI_DRAWN "ONUIDRAWN"               // FrameEventArgs: the UI thread has built the editor's UI of a frame
#define EVENT_GAME_UI_DRAWN "ONGAMEUIDRAWN"      // FrameEventArgs: the Game UI thread has built the game's UI of a frame, while it plays

// Asset loading. Raised by AssetJobLoader and AsyncAssetLoader, and delivered on the main thread like the threading events.
// Argument types are in Args/AssetLoadEventArgs.hpp
#define EVENT_ASSET_LOAD_COMPLETED "ONASSETLOADCOMPLETED"  // AssetLoadEventArgs: the asset is loaded and can be used
#define EVENT_ASSET_LOAD_FAILED "ONASSETLOADFAILED"        // AssetLoadEventArgs: preparing or committing an asset threw
#define EVENT_ASSET_LOADS_IDLE "ONASSETLOADSIDLE"          // AssetLoadsIdleArgs: every load handed to AssetJobLoader is done

// Loading project and scene files. Raised by ProjectSceneLoadManager, always on the main thread, in the order the files are applied.
// Argument type is in Args/FileLoadEventArgs.hpp
#define EVENT_PROJECT_LOAD_STARTED "ONPROJECTLOADSTARTED"      // FileLoadEventArgs: the request was made and a job thread is reading the project file
#define EVENT_PROJECT_LOAD_COMPLETED "ONPROJECTLOADCOMPLETED"  // FileLoadEventArgs: the project file is read and applied; its entry scene follows
#define EVENT_PROJECT_LOAD_FAILED "ONPROJECTLOADFAILED"        // FileLoadEventArgs: the file couldn't be read or taken over; the project is as it was
#define EVENT_SCENE_LOAD_STARTED "ONSCENELOADSTARTED"          // FileLoadEventArgs: a scene request was made, or a project's entry scene is about to be applied
#define EVENT_SCENE_LOAD_COMPLETED "ONSCENELOADCOMPLETED"      // FileLoadEventArgs: the scene file is read and applied (EVENT_ONSCENELOAD, from HierarchyManager, came just before)
#define EVENT_SCENE_LOAD_FAILED "ONSCENELOADFAILED"            // FileLoadEventArgs: the file couldn't be read or applied; the hierarchy is as it was
