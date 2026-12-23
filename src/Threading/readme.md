# Threading and background loading

Which threads the engine runs on, how to run work on them and beside them, how to load a new type of asset, and how all of it
uses the event system.

## The threads

`ThreadManager` is a singleton that owns every thread:

| Thread | How many | What it does |
| --- | --- | --- |
| **Main** | 1 | runs the program: window messages, the scene, scripts, physics, finishing loads |
| **Render** | 1 | draws every view (game, editor, later targets) and the UI, and shows the frame |
| **UI** | 1 | builds the editor's ImGui panels |
| **Game UI** | 1 | builds the ImGui the game draws itself (scripts' `on GUI`), while it plays |
| Job threads | up to 8 | short work from everywhere: loading assets, reading files |
| Threads of their own | as needed | whatever blocks or lives on: the script compiler, a watcher |

The first four are the *engine threads*. They have [a section of their own](#the-engine-threads).

## Which one do I need?

| I want to... | Use | Runs on |
| --- | --- | --- |
| do some work that ends soon: compute, convert, read a file | `ThreadManager::Submit` | the shared job threads (up to 8) |
| wait a long time for something: a process, a socket, a tool | `ThreadManager::StartThread` | a thread of its own, once |
| handle things one by one, in order: a log, a network sender | `QueueThread<T>` | a thread of its own, until stopped |
| anything else that lives on: a watcher, a server | your own class derived from `WorkerThread` | a thread of its own, until stopped |
| add a type of asset (fonts, clips, LUTs) | `AsyncAssetLoader` | job threads, then the main thread |
| load data that is part of another asset, or no asset at all | `AssetJobLoader::Load` | job threads, then the main thread |
| do something on the main thread, from any thread | `PostToMainThread`, or an event | the main thread, next frame |
| have an engine thread do something, and wait for it | `RunOn` | Main, Render, UI or Game UI |
| have an engine thread do something, and go on | `PostTo` | Main, Render, UI or Game UI |
| handle an event on another engine thread than Main | `SubscribeOn` | that thread |
| draw another view, window or target | a `RenderView` in the frame | Render |

Don't create a `std::thread` yourself. A thread the manager doesn't know has no name in the debugger, reports no errors,
and isn't stopped before the engine is torn down.

## The rules

1. **Only the thread with the engine access touches engine objects.** That is Main, or the thread Main is waiting for
   ([below](#engine-access)). Jobs, other threads and posted work never have it: they take plain data in and give plain
   data back.
2. **A job never waits** for another job, for a load, or for the main thread. If every job thread waits, nothing is left to
   run what they wait for. `Wait` and `WaitIdle` refuse and print a message when they are called from a job.
3. **Blocking work doesn't belong on the job threads.** Eight jobs that wait for a socket stop all loading. Use `StartThread`.
4. **`onDone` and posted work run later.** Don't capture something that may be deleted by then. Managers that live as long as
   the engine are fine; for a hierarchy object capture its `Ref` and check it.
5. **Report failure by throwing.** The exception never crosses threads by itself: it becomes an event (below), and the engine
   prints it.
6. **Call `WaitFor(EngineThread::Render)` before you delete or change something a frame may be drawing,** and before you use
   the device context. The asset loaders, `RenderTarget` and `ModelManager` already do.

## The engine threads

### One frame

```
Main    | messages, events, loads | wait | scripts | wait | physics, copy the scene | wait | next frame ...
UI      |                         panels |                                    finish UI |
Game UI |                                          on GUI |
Render  | draws the frame before this one ................................. present |   | draws this frame ...
```

- **Main, UI and Game UI take turns.** Panels and scripts read and change the scene directly, so Main waits while they draw.
- **Game UI works only while the game plays:** after Play in the editor, and always in a game without the editor
  (`--release`). There it also finishes the UI, and UI has nothing to do.
- `GUIManager` picks the thread: `DrawUI`, `DrawGameUI` and `FinishFrame` are called from Main.
- **Render works beside both.** It draws from a `RenderFrame`, which holds copies, while Main is on the next frame. This is
  where the time is won.
- **Main is at most one frame ahead.** `RendererManager::SubmitFrame` first waits for the frame before.
- **Settings that rebuild the renderer** (another renderer, MSAA, the sky, the window size) are applied on Render while Main
  waits. Another renderer only needs `EVENT_RENDER_CHANGE`: `SubmitFrame` swaps to it before it draws the next frame, builds
  its passes once for the scene in that frame, and writes how long it took to the console.

### Engine access

Exactly one thread at a time may touch engine objects. Main has this access, and `RunOn` passes it on for as long as Main waits:

```cpp
auto& threads = ThreadManager::GetInstance();

// Runs there, waits, returns the result. The work may use the scene, because Main is waiting.
int rows = threads.RunOn(EngineThread::UI, "count rows", [&] { return panel.CountRows(); });

// Returns at once. The work has no access, so it gets copies.
threads.PostTo(EngineThread::Render, "save screenshot", [pixels = std::move(pixels)] { Save(pixels); });

// Until Render has nothing left to do
threads.WaitFor(EngineThread::Render);
```

- `RunOn` can be nested, also back to a thread that is waiting. A panel on UI opens a file dialog that way: dialogs must run on
  Main, which owns the window. `gbe::FileDialogue` does it for you.
- An exception in `RunOn` arrives at the caller. One in `PostTo` becomes `EVENT_JOB_FAILED`, with the thread's name.
- Ask `HasEngineAccess()` before touching the engine, not `IsMainThread()`: panels run on UI and scripts' `on GUI` on
  Game UI, both with the access.
- `RunOn` without the access throws `std::logic_error`. That is what makes a deadlock between engine threads impossible.
- Never hold a mutex while calling `RunOn` or `WaitFor`.

### Adding a view, a window or a render target

`AnitoTracer_App::Render` puts the frame together. Another picture of the scene is another view:

```cpp
RenderData mirror;                               // its camera, and what it can see
mirror.ViewMatrix = ...;
mirror.Models = renderData.Models;
frame.Views.push_back({ RenderViewKind::Game, m_pMirrorTarget, std::move(mirror) }); // nullptr = the back buffer
```

- Views are drawn in order, all by the one Render thread: they share the device context.
- Views of one kind share its TAA history and post processing textures. One that is drawn beside the game or the editor view
  needs its own `RenderViewKind`, with its passes in `RendererManager::PassesFor`.
- Put copies in the frame. Render never reads the scene, `ProjectLoader` or `UserSettings`.

### Adding an engine thread

For a part of the engine that runs all the time, such as audio or physics:

1. Add it to `EngineThread` before `Count`, and to `ToString`, in `EngineThreads.hpp/.cpp`. It is now started, stopped and
   named, and `RunOn`, `PostTo`, `WaitFor` and `SubscribeOn` work with it.
2. Begin with `RunOn` where Main does that work today. Nothing else changes, because Main waits.
3. To gain time, make it work beside Main: copy what it needs, hand that over with `PostTo`, and call `WaitFor` before the next
   one. `RendererManager::SubmitFrame` is the example.

A thread that isn't part of every frame doesn't belong here. See [Adding a kind of thread](#adding-a-kind-of-thread).

### Is it a threading bug?

Start the engine with `--single-thread`. Main then does the work of the other three itself, in the same order. A bug that is
still there has nothing to do with these threads.

### What could come next

- **Panels beside Main:** the panels would have to send their changes as commands, instead of changing the scene themselves.
  Then `DrawUI` can go from `RunOn` to `PostTo`.
- **Game UI beside UI:** both draw into the one ImGui frame now, the game over the panels. With an ImGui context of its own the
  game's UI could be drawn into the game view itself. ImGui's current context is one global variable, so to use two at the
  same time it has to be made `thread_local` (`GImGui` in `imconfig.h`).
- **Views recorded side by side:** each view on a job thread with a deferred context, and Render submits them.
- **More frames ahead:** `SubmitFrame` would count frames instead of waiting for the last one, and `UIRenderer` needs as many
  copies. It smooths out slow frames, but adds delay to the input.

## Running work

```cpp
#include "ThreadManager.hpp"   // link anito::threading

auto& threads = ThreadManager::GetInstance();

// A job, with its result handed to the main thread in the next frame
threads.Submit("bake light probes",
    [scene = CopySceneData()] { return Bake(scene); },          // job thread
    [this](ProbeData&& probes) { Upload(std::move(probes)); }); // main thread

// A job, when you want to wait for the result yourself (never from another job)
std::future<int> count = threads.Submit("count triangles", [mesh] { return Count(mesh); });

// Something that blocks. The token says when the engine wants to close.
threads.StartThread("Texture compressor",
    [command](std::stop_token stopToken) { return RunProcess(command, stopToken); },
    [this](int exitCode) { OnCompressed(exitCode); });
```

`ScriptBuildDriver` is the real example of `StartThread`: it runs the script compiler.

`onDone` is only called if the work succeeded. The engine waits at exit for jobs and threads that are running, so long work
should look at the stop token and end early.

## Adding a kind of thread

**In order, one at a time:** `QueueThread<T>` needs only a handler.

```cpp
#include "QueueThread.hpp"

auto* writer = threads.CreateWorker<QueueThread<std::string>>("Log writer",
    [file = std::ofstream("log.txt")](std::string& line) mutable { file << line << '\n'; });

writer->Push("hello"); // any thread, returns at once
```

It finishes what was pushed before it stops.

**Anything else:** derive from `WorkerThread` and write `Run`.

```cpp
class FileWatcher : public WorkerThread {
public:
    explicit FileWatcher(std::filesystem::path folder)
        : WorkerThread("File watcher"), m_Folder(std::move(folder)) {}

protected:
    void Run(std::stop_token stopToken) override {
        while (!SleepFor(stopToken, std::chrono::seconds(1))) { // true means: stop
            if (HasChanged(m_Folder)) {
                gbe::EventSystem::DispatchTo(EVENT_FILES_CHANGED, std::make_unique<FilesChangedArgs>(m_Folder));
            }
        }
    }

private:
    std::filesystem::path m_Folder;
};

threads.CreateWorker<FileWatcher>("Assets");   // main thread; nullptr if the name is taken
threads.DestroyWorker("File watcher");         // optional: Shutdown stops whatever is left
```

- `Run` must return soon after the token asks for it. Use `SleepFor`, or wait on a `std::condition_variable_any` with the
  token. A plain `sleep` or `wait` can't be interrupted and holds up the exit.
- Members that other threads use too need a mutex or `std::atomic`.
- The class needs no destructor for safety: only `ThreadManager` starts and deletes a worker, and it stops it first.
- After `DestroyWorker` the pointer from `CreateWorker` is dead, so nobody may still be pushing to it.

A kind of thread that several features will use belongs in this folder, next to `QueueThread.hpp`.

## How assets are loaded

```
AssetPipeline::PrefetchFolder / IncludeFolder        which folders
  BatchLoader                                        which files, by extension; .ani files and GUIDs
    AsyncAssetLoader (ModelManager, ...)             one per type: cache, Prepare, Commit
      AssetJobLoader                                 runs the two halves, limits memory, waits, events
        ThreadManager                                job threads and the main thread queue
```

Every load has two halves:

- **Prepare** runs on a job thread. All the slow work goes here: reading, decoding, converting.
- **Commit** runs on the main thread. It makes the GPU object or whatever else needs the engine, and should be quick.

`BatchLoader` first prefetches every file in the folder, so all the Prepares run side by side, and then loads them one after
another. Each load finds its file prepared or waits for it, and other finished loads are committed during that wait.

## Adding a type of asset

The example is a color lookup table in `.cube` files. There are four steps; the threads, the cache, the waiting, the events
and the `.ani` files come with them.

**1. Name the type** in `src/Asset/Types/TypeConstants.hpp`:

```cpp
#define ASSETTYPE_LUT "LUT"
```

**2. Describe it to the asset database** in `src/Asset/Types/IColorLut.hpp`. Copy `IAudioClip.hpp` and change the names.

**3. Write the manager** in the library that uses the asset, which links `anito::asset` and `anito::threading`:

```cpp
#include "AsyncAssetLoader.hpp"
#include "Types/IColorLut.hpp"

class ColorLut : public IColorLut { public: RefCntAutoPtr<ITextureView> view; };

// What Prepare hands to Commit: plain data, no engine objects
struct DecodedLut { int size = 0; std::vector<float> texels; };

class LutManager : public AsyncAssetLoader<ColorLut, DecodedLut> {
public:
    static LutManager& GetInstance() {
        static LutManager instance;
        instance.AssignSelfAsLoader();
        return instance;
    }

protected:
    // Job thread
    DecodedLut Prepare(const std::string& path, PrepareMode mode) override {
        std::ifstream file(path);
        if (!file) throw std::runtime_error("the file could not be opened");
        return ParseCube(file);
    }

    // Main thread
    std::unique_ptr<ColorLut> Commit(const std::string& path, DecodedLut&& decoded) override {
        auto lut = std::make_unique<ColorLut>();
        lut->view = CreateVolumeTexture(decoded);
        return lut;
    }

private:
    LutManager() : AsyncAssetLoader(ASSETTYPE_LUT) {}
};
```

**4. Register it** with one line in the constructor in `src/Asset/AssetPipeline.cpp`:

```cpp
RegisterAssetType<IColorLut>({ ".cube" }, LutManager::GetInstance());
```

Every `.cube` file in `Assets` and in the project folder is now loaded in the background, and `gbe::AssetRef<ColorLut>`
finds it by GUID. In code:

```cpp
ColorLut* lut = LutManager::GetInstance().Load(path); // cached, or waits, or loads it now. nullptr if it failed
LutManager::GetInstance().Prefetch(path);             // starts early, returns at once
```

Things to know:

- **Prepare runs beside other Prepares** of the same manager. Work on local variables; a member it writes needs a mutex.
- **Paths are the cache key,** so `Prefetch` and `Load` must be given the same spelling. `AssetPipeline` always passes
  absolute, normalised paths.
- **Assets made of other files** (a model and its textures): start those loads in Prepare with
  `AssetJobLoader::Load(type, name, prepare, commit)` when the mode is `Background`, and wait for them in Commit. Don't wait
  in Prepare. `ModelManager::RequestTexture` and `WaitForTexture` show it, including two models that share a texture.
- **Release GPU objects** the way `ModelManager` does: call `ClearLoaded()` from the manager's own clean-up.
- **Loading during play:** `Load` waits, which can cost a frame or more. To avoid that, use `AssetJobLoader::Load` with a
  commit: it is committed in a later frame, at most about 8 ms of commits per frame (`SetFrameBudget`).
- **Memory:** at most 16 loads with a commit are prepared and not yet committed (`SetMaxUncommitted`). Prefetched assets are
  not limited, because only `Load` knows when they are used up.

If a type has nothing slow to do, skip all of this and call `BatchLoader::RegisterCategory` with a plain function. Audio does:
loading a clip only notes its path, and miniaudio opens the file when it is played. If clips are ever to be decoded ahead of
time, `AudioManager` becomes an `AsyncAssetLoader<AudioClip, DecodedAudio>` in the same four steps.

## Events

**Dispatching:** call `gbe::EventSystem::DispatchTo` from any thread. With the engine access (Main, a panel, a script) the
subscribers run at once, as always. Without it (a job, a frame on Render) the event is queued and they run on the main thread
in the next frame. A subscriber therefore never needs a lock, and an existing event can be sent from a job without changing
who listens to it.

**Subscribing:**

```cpp
m_OnLoaded = gbe::ScopedSubscription::Create<AssetLoadEventArgs>(EVENT_ASSET_LOAD_COMPLETED,
    [](const AssetLoadEventArgs* args) { std::cout << args->assetType << " " << args->assetName << " is ready\n"; });
```

The type in `<...>` must be the event's own argument type. With another one the subscriber is never called.

**Subscribing on another engine thread:** the handler gets a copy of the arguments, and has no engine access.

```cpp
m_OnResized = threads.SubscribeOn<WindowResizeArgs>(EngineThread::Render, "EVENT_ONWINDOWRESIZE",
    [this](const WindowResizeArgs* args) { m_Overlay.Resize(args->width, args->height); });
```

Ending the subscription doesn't take back what is already posted: call `WaitFor` before deleting what the handler uses.

| Event | Arguments | When |
| --- | --- | --- |
| `EVENT_FRAME_RENDERED` | `FrameEventArgs` | Render has drawn a frame; `seconds` and `views` say how long and how many |
| `EVENT_UI_DRAWN` | `FrameEventArgs` | UI has built the editor's UI of a frame |
| `EVENT_GAME_UI_DRAWN` | `FrameEventArgs` | Game UI has built the game's UI of a frame, while it plays; same `frame` as above |
| `EVENT_RENDER_START` / `_END` | `EventArgs` | Main begins to put a frame together / has handed it to Render |
| `EVENT_THREAD_STARTED` / `_STOPPED` | `ThreadEventArgs` | a thread of any kind, engine threads too, started or ended |
| `EVENT_THREAD_FAILED` | `ThreadEventArgs` | an exception ended it, or it couldn't start |
| `EVENT_JOB_COMPLETED` | `JobEventArgs` | a job finished; `seconds` is how long it ran |
| `EVENT_JOB_FAILED` | `JobEventArgs` | a job, posted work or a `QueueThread` item threw |
| `EVENT_JOBS_IDLE` | `JobsIdleArgs` | no job is queued or running any more |
| `EVENT_ASSET_LOAD_COMPLETED` | `AssetLoadEventArgs` | an asset is ready to use |
| `EVENT_ASSET_LOAD_FAILED` | `AssetLoadEventArgs` | Prepare or Commit threw; `error` says what |
| `EVENT_ASSET_LOADS_IDLE` | `AssetLoadsIdleArgs` | every load handed to `AssetJobLoader` is done |
| `EVENT_PROJECT_LOAD_*`, `EVENT_SCENE_LOAD_*` | `FileLoadEventArgs` | see `ProjectSceneLoadManager.hpp` |

`AnitoTracer_App` already prints every `_FAILED` event. For a progress bar, read `AssetJobLoader::GetStats()` each frame:
`(finished + failed) / total`.

**Adding an event:** put its name in `ObjectSystems/Event/EventDefines.hpp`, its arguments (a struct derived from
`gbe::EventArgs`) in `ObjectSystems/Event/Args/`, and include that file in `EventIncludes.hpp`. Give the struct copies of the
data, not pointers: it may be delivered a frame later.

Frame, threading and asset events are delivered by `PumpMainThread`, once per frame. Start-up blocks the main thread, so what
happens during it is delivered together in the first frame.

## Start, frame and exit

`AnitoTracer_App` does this; the order matters if you change it.

1. **Start:** `ThreadManager::Initialize` comes before anything that loads. The calling thread becomes the main thread, and
   Render, UI, Game UI and the job threads are started.
2. **Every frame:** `PumpMainThread` runs posted work, commits and events in the order they arrived. If one throws, it is
   reported and the rest still run.
3. **Exit:** `ProjectSceneLoadManager`, then `AssetJobLoader`, then `ThreadManager` are shut down, before the scene and the
   device go. Loads that aren't committed are dropped, queued jobs finish, and every thread is stopped, the engine threads last.
