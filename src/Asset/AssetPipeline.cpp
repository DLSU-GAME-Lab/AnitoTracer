#include "AssetPipeline.hpp"

#include "AssetLoading/BatchLoader.hpp"

#include "Models/ModelManager.hpp"

#include "AudioManager.hpp"

namespace {
    struct ProjectLoadScope {
        ~ProjectLoadScope() { gbe::AssetDatabase::EndProjectLoad(); }
    };
}

AssetPipeline::AssetPipeline() {
	gbe::AssetType::register_value(ASSETTYPE_MODEL);
	gbe::AssetType::register_value(ASSETTYPE_TEXTURE);
    gbe::AssetType::register_value(ASSETTYPE_AUDIO);

    gbe::BatchLoader::RegisterCategory<IModel>(
        ASSETTYPE_MODEL,
        { ".obj", ".fbx", ".gltf", ".glb" },
        ".ani",
        [](const fs::path& src) { 
            return ModelManager::GetInstance().LoadModel(src.string()); //Connect asset system to asset loader
        },
        false,
        gbe::BatchLoader::MetaNamingStrategy::AppendToFilename,
        [](const fs::path& src) {
            ModelManager::GetInstance().PrefetchModel(src.string()); // the file read and its textures decoded on job threads
        }
    );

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
