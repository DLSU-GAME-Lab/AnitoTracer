#pragma once

#include <cstddef>
#include <cstdint>

#include "EventSystem.hpp"

// EVENT_FRAME_RENDERED, EVENT_UI_DRAWN and EVENT_GAME_UI_DRAWN: an engine thread is done with its part of a frame
struct FrameEventArgs : public gbe::EventArgs {
    std::uint64_t frame;  // counts from 1
    double seconds;       // how long the thread worked on it (for a frame: until the graphics driver took it, waiting for the screen included)
    std::size_t views;    // EVENT_FRAME_RENDERED only: how many views were drawn

    FrameEventArgs(std::uint64_t frameNumber, double workSeconds, std::size_t viewCount = 0)
        : frame(frameNumber), seconds(workSeconds), views(viewCount) {
    }
};
