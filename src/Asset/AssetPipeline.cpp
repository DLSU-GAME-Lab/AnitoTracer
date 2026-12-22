#include "AssetPipeline.hpp"

#include "AssetLoading/BatchLoader.hpp"

#include "Models/ModelManager.hpp"

#include "AudioManager.hpp"
#include "Types/AnimationClip.hpp"

namespace {
    struct ProjectLoadScope {
        ~ProjectLoadScope() { gbe::AssetDatabase::EndProjectLoad(); }
    };

    // Connects a type of asset to its manager, an AsyncAssetLoader: files with these extensions are read on the job threads
    // and loaded with the folder they are in. TMeta is the type's interface (IModel), which its .ani file describes.
    template <typename TMeta, typename TLoader>
    void RegisterAssetType(const std::vector<std::string>& extensions, TLoader& loader)
    {
        gbe::AssetType::register_value(loader.GetTypeName());
        gbe::BatchLoader::RegisterCategory<TMeta>(
            loader.GetTypeName(),
            extensions,
            ".ani",
            [&loader](const fs::path& src) -> TMeta* { return loader.Load(src.string()); },
            false,
            gbe::BatchLoader::MetaNamingStrategy::AppendToFilename,
            [&loader](const fs::path& src) { loader.Prefetch(src.string()); }
        );
    }
}

// Every type of asset is registered here. How to add one: src/Threading/readme.md

AssetPipeline::AssetPipeline() {
	gbe::AssetType::register_value(ASSETTYPE_TEXTURE);
    gbe::AssetType::register_value(ASSETTYPE_AUDIO);
    gbe::AssetType::register_value(ASSETTYPE_ANIMATION);

    RegisterAssetType<IModel>({ ".obj", ".fbx", ".gltf", ".glb" }, ModelManager::GetInstance());

    // Loading a clip only notes its path (miniaudio opens the file when it is played), so there is nothing to do ahead of time
    gbe::BatchLoader::RegisterCategory<IAudioClip>(
        ASSETTYPE_AUDIO,
        { ".wav" },
        ".ani",
        [](const fs::path& src) { 
            return AudioManager::GetInstance().LoadClip(src.string());
        },
        false,
        gbe::BatchLoader::MetaNamingStrategy::AppendToFilename
    );

    gbe::BatchLoader::RegisterCategory<AnimationClip>(
        ASSETTYPE_ANIMATION,
        { ".anim" },
        ".ani",
        [](const fs::path& src) {
            return AnimationAssetRegistry::Load(src);
        },
        false,
        gbe::BatchLoader::MetaNamingStrategy::AppendToFilename
    );
}

void AssetPipeline::IncludeFolder(std::filesystem::path folderpath)
{
    GetInstance();
    folderpath = std::filesystem::absolute(folderpath).lexically_normal();
    gbe::AssetDatabase::RegisterDirectory(folderpath);
    gbe::BatchLoader::ReloadDirectory(folderpath);
}

void AssetPipeline::PrefetchFolder(std::filesystem::path folderpath)
{
    GetInstance();
    folderpath = std::filesystem::absolute(folderpath).lexically_normal();
    gbe::BatchLoader::PrefetchDirectory(folderpath);
}

void AssetPipeline::IncludeProjectFolder(std::filesystem::path folderpath)
{
    GetInstance();
    folderpath = std::filesystem::absolute(folderpath).lexically_normal();
    gbe::AssetDatabase::BeginProjectLoad(folderpath);
    ProjectLoadScope scope;
    gbe::BatchLoader::ReloadDirectory(folderpath);
}

void AssetPipeline::RescanProjectFolder(std::filesystem::path folderpath)
{
    GetInstance();
    folderpath = std::filesystem::absolute(folderpath).lexically_normal();
    gbe::BatchLoader::RescanProjectDirectory(folderpath);
}
