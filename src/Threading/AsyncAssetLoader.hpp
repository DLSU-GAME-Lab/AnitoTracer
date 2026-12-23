#pragma once

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

#include "AssetJobLoader.hpp"
#include "AssetLoading/AssetLoader.hpp"

// Base class for the manager of one type of asset (ModelManager is one). It caches the assets by path and loads their
// files on the job threads; the type itself only says how a file is read and what is made of it:
//
//   Prepare   on a job thread: read and decode the file into TPrepared, a struct of your own
//   Commit    on the main thread: make the asset from it (GPU objects, handles of other libraries)
//
//     class FontManager : public AsyncAssetLoader<Font, DecodedFont> {
//         ...
//         DecodedFont Prepare(const std::string& path, PrepareMode mode) override;
//         std::unique_ptr<Font> Commit(const std::string& path, DecodedFont&& decoded) override;
//     };
//
// Both report a failure by throwing. Load then returns nullptr and EVENT_ASSET_LOAD_FAILED carries the message; an asset
// that is ready to use raises EVENT_ASSET_LOAD_COMPLETED. readme.md shows the whole of adding a type.
template <typename TAsset, typename TPrepared>
class AsyncAssetLoader : public gbe::AssetLoader<TAsset> {
public:
    // The asset at this path: the cached one, or loaded now. Waits for the job thread if the asset was prefetched, and does
    // both halves right here if it wasn't. nullptr if it can't be loaded. Main thread.
    TAsset* Load(const std::string& path);

    // Starts Prepare on a job thread and returns at once; the next Load of the same path uses it. Does nothing for an asset
    // that is loaded or already asked for. Main thread.
    void Prefetch(const std::string& path);

    // The asset if it is loaded, else nullptr
    TAsset* FindLoaded(const std::string& path) const
    {
        const auto found = m_Loaded.find(path);
        return found != m_Loaded.end() ? found->second.get() : nullptr;
    }

    const std::string& GetTypeName() const { return m_TypeName; }

    // The prefetched assets that are still being prepared
    int CheckAsynchronousTasks() override
    {
        int count = 0;
        for (const auto& [path, ticket] : m_Prefetched) count += ticket.IsDone() ? 0 : 1;
        return count;
    }

protected:
    // typeName: the type's constant in TypeConstants.hpp
    explicit AsyncAssetLoader(std::string typeName) : m_TypeName(std::move(typeName)) {}

    enum class PrepareMode {
        Background, // on a job thread, ahead of time: loads of parts (textures) are worth starting too
        Immediate   // inside Load on the main thread
    };

    // Reads the file. Runs on a job thread, beside the main thread and other Prepares: it must not touch the device, the
    // caches or other engine objects, nor wait for another load. Members it writes need a mutex.
    virtual TPrepared Prepare(const std::string& path, PrepareMode mode) = 0;

    // Makes the asset. Runs on the main thread, inside Load. It may load and wait for other assets.
    virtual std::unique_ptr<TAsset> Commit(const std::string& path, TPrepared&& prepared) = 0;

    // Deletes every asset and forgets what was prefetched. While the engine runs, WaitFor(EngineThread::Render) first: the
    // frame that is being drawn may use them
    void ClearLoaded()
    {
        m_Prefetched.clear();
        m_Loaded.clear();
    }

private:
    TAsset* Fail(const std::string& path, const std::string& error)
    {
        ThreadManager::GetInstance().QueueEvent(EVENT_ASSET_LOAD_FAILED, std::make_unique<AssetLoadEventArgs>(m_TypeName, path, error));
        return nullptr;
    }

    const std::string m_TypeName;
    std::unordered_map<std::string, std::unique_ptr<TAsset>> m_Loaded;                     // with the engine access only, by path
    std::unordered_map<std::string, AssetJobLoader::Ticket<TPrepared>> m_Prefetched;       // with the engine access only, by path
};

// ---------------------------------------------------------------------------------------------------------------

template <typename TAsset, typename TPrepared>
void AsyncAssetLoader<TAsset, TPrepared>::Prefetch(const std::string& path)
{
    if (!ThreadManager::GetInstance().HasEngineAccess()) {
        std::cerr << "[Assets] Prefetch of '" << path << "' ignored: not on the main thread" << std::endl;
        return;
    }
    if (m_Loaded.count(path) != 0 || m_Prefetched.count(path) != 0) return;

    m_Prefetched.emplace(path, AssetJobLoader::GetInstance().Load(m_TypeName, path,
        [this, path] { return Prepare(path, PrepareMode::Background); }));
}

template <typename TAsset, typename TPrepared>
TAsset* AsyncAssetLoader<TAsset, TPrepared>::Load(const std::string& path)
{
    if (!ThreadManager::GetInstance().HasEngineAccess()) {
        return Fail(path, "Load is for the main thread; a job can't make engine objects");
    }
    if (TAsset* loaded = FindLoaded(path)) return loaded;

    // Commit may use the device context, or change what the frame that is being drawn uses
    ThreadManager::GetInstance().WaitFor(EngineThread::Render);

    try {
        std::unique_ptr<TAsset> asset;
        if (const auto prefetched = m_Prefetched.find(path); prefetched != m_Prefetched.end()) {
            AssetJobLoader::Ticket<TPrepared> ticket = prefetched->second;
            const bool ready = ticket.Wait(); // commits the other loads that are ready meanwhile
            if (!ready && !ticket.HasFailed()) {
                return Fail(path, "Load was called from a commit callback before the file was read");
            }
            m_Prefetched.erase(path); // by path: what was committed meanwhile may have changed the map
            if (!ready) return nullptr; // AssetJobLoader has reported why
            asset = Commit(path, ticket.Take());
        }
        else {
            asset = Commit(path, Prepare(path, PrepareMode::Immediate));
        }
        if (!asset) return Fail(path, "nothing could be made of the file");

        TAsset* loaded = asset.get();
        m_Loaded[path] = std::move(asset);
        ThreadManager::GetInstance().QueueEvent(EVENT_ASSET_LOAD_COMPLETED, std::make_unique<AssetLoadEventArgs>(m_TypeName, path));
        return loaded;
    }
    catch (const std::exception& exception) {
        return Fail(path, exception.what());
    }
    catch (...) {
        return Fail(path, "unknown error");
    }
}
