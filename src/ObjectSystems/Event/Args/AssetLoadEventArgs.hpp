#pragma once

#include <cstddef>
#include <string>
#include <utility>

#include "EventSystem.hpp"

// Payloads of the asset loading events in EventDefines.hpp.
// AssetJobLoader and AsyncAssetLoader raise them from whichever thread it happens on and deliver them on the main thread.

// EVENT_ASSET_LOAD_COMPLETED, EVENT_ASSET_LOAD_FAILED
struct AssetLoadEventArgs : public gbe::EventArgs {
    std::string assetType; // ASSETTYPE_MODEL, ASSETTYPE_TEXTURE, ..., or what the load was called ("scene file")
    std::string assetName; // the name the load was given: its path, as a rule
    std::string error;     // EVENT_ASSET_LOAD_FAILED only

    AssetLoadEventArgs(std::string type, std::string name, std::string errorMessage = {})
        : assetType(std::move(type)), assetName(std::move(name)), error(std::move(errorMessage)) {
    }
};

// EVENT_ASSET_LOADS_IDLE: nothing is waiting, being prepared or waiting to be committed any more
struct AssetLoadsIdleArgs : public gbe::EventArgs {
    std::size_t loaded; // loads that finished since the previous EVENT_ASSET_LOADS_IDLE
    std::size_t failed;

    AssetLoadsIdleArgs(std::size_t loadedCount, std::size_t failedCount)
        : loaded(loadedCount), failed(failedCount) {
    }
};
