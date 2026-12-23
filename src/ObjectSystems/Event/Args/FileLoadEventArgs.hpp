#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "EventSystem.hpp"

// Payload of the project and scene file loading events in EventDefines.hpp.
// ProjectSceneLoadManager raises them on the main thread, in the order the files are applied.

enum class LoadFileKind { Project, Scene };

struct FileLoadEventArgs : public gbe::EventArgs {
    std::uint64_t requestId;  // the id ProjectSceneLoadManager gave the request. A project request and the entry scene it loads share it
    LoadFileKind kind;
    std::string path;         // the file this event is about
    std::string error;        // *_LOAD_FAILED only
    double readSeconds;       // how long the job thread took to read and parse the file (COMPLETED and FAILED)
    double applySeconds;      // how long the main thread took to apply it (COMPLETED)

    FileLoadEventArgs(std::uint64_t id, LoadFileKind fileKind, std::string filePath, std::string errorMessage = {},
        double read = 0.0, double apply = 0.0)
        : requestId(id), kind(fileKind), path(std::move(filePath)), error(std::move(errorMessage)),
        readSeconds(read), applySeconds(apply) {
    }
};
