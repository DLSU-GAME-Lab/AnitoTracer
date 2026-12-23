#pragma once

#include ANITO_SERIALIZATION_INCLUDES

#include "Meta/AssetRef_meta.hpp"
#include "Meta/IAsset_meta.hpp"
#include "Meta/GUID_meta.hpp"
#include "Meta/DynamicEnum_meta.hpp"

#include "Types/TypeConstants.hpp"

#include "AssetRef.hpp"
#include "AutoSerializer_AssetRef.hpp"

#include "AssetLoading/AssetLoader.hpp"

#include "Organization/SingletonMacro.hpp"

#include <filesystem>

class AssetPipeline {
	SINGLETON_MACRO_CUSTOM(AssetPipeline);

public:
	// Starts the slow part of loading the folder's assets on the job threads (models: reading the files, decoding the
	// textures), without loading anything. IncludeFolder and IncludeProjectFolder do this themselves; calling this first, with
	// the same path, gives the background work a head start (while the window and the device are made, say). Main thread.
	static void PrefetchFolder(std::filesystem::path folderpath);
	static void IncludeFolder(std::filesystem::path folderpath);
	static void IncludeProjectFolder(std::filesystem::path folderpath);
	static void RescanProjectFolder(std::filesystem::path folderpath);
};