# Threading and background loading

How to run work off the main thread, how to load a new type of asset, and how both use the event system.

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

Don't create a `std::thread` yourself. A thread the manager doesn't know has no name in the debugger, reports no errors,
and isn't stopped before the engine is torn down.

## The rules

1. **Engine objects, the render device and the immediate context are main thread only.** Work on another thread takes
   plain data in and gives plain data back.
2. **A job never waits** for another job, for a load, or for the main thread. If every job thread waits, nothing is left to
   run what they wait for. `Wait` and `WaitIdle` refuse and print a message when they are called from a job.
3. **Blocking work doesn't belong on the job threads.** Eight jobs that wait for a socket stop all loading. Use `StartThread`.
4. **`onDone` and posted work run later.** Don't capture something that may be deleted by then. Managers that live as long as
   the engine are fine; for a hierarchy object capture its `Ref` and check it.
5. **Report failure by throwing.** The exception never crosses threads by itself: it becomes an event (below), and the engine
   prints it.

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

**Dispatching:** call `gbe::EventSystem::DispatchTo` from any thread. On the main thread the subscribers run at once, as
always. On any other thread the event is queued and they run on the main thread in the next frame. A subscriber therefore
never needs a lock, and an existing event can be sent from a job without changing who listens to it.

**Subscribing:**

```cpp
m_OnLoaded = gbe::ScopedSubscription::Create<AssetLoadEventArgs>(EVENT_ASSET_LOAD_COMPLETED,
    [](const AssetLoadEventArgs* args) { std::cout << args->assetType << " " << args->assetName << " is ready\n"; });
```

The type in `<...>` must be the event's own argument type. With another one the subscriber is never called.

| Event | Arguments | When |
| --- | --- | --- |
| `EVENT_THREAD_STARTED` / `_STOPPED` | `ThreadEventArgs` | a thread of any kind started or ended |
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

Threading and asset events are delivered by `PumpMainThread`, once per frame. Start-up blocks the main thread, so what
happens during it is delivered together in the first frame.

## Start, frame and exit

`AnitoTracer_App` does this; the order matters if you change it.

1. **Start:** `ThreadManager::Initialize` comes before anything that loads. The calling thread becomes the main thread.
2. **Every frame:** `PumpMainThread` runs posted work, commits and events in the order they arrived. If one throws, it is
   reported and the rest still run.
3. **Exit:** `ProjectSceneLoadManager`, then `AssetJobLoader`, then `ThreadManager` are shut down, before the scene and the
   device go. Loads that aren't committed are dropped, queued jobs finish, and every thread is stopped.
