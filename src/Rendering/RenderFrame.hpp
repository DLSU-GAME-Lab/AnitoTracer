#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "RenderData.hpp"
#include "RenderTarget.hpp"
#include "../Asset/ProjectSettings.hpp"
#include "../UserSettings.hpp"

// How a view is drawn (RendererManager::ViewPasses): with which renderer and which post processing
enum class RenderViewKind {
    Game,   // the renderer selected in the Rendering menu, with all post processing
    Editor, // the deferred renderer, with only the display pass
};

// One picture of the scene in a frame
struct RenderView {
    RenderViewKind Kind = RenderViewKind::Game;
    Diligent::RenderTarget* pTarget = nullptr; // nullptr: straight to the back buffer
    Diligent::RenderData Data;                 // the camera and everything it may see
};

// Everything the Render thread needs to draw one frame, put together by the main thread and handed over with
// RendererManager::SubmitFrame. While it is drawn the main thread works on the next one, so nothing in here may be read
// from the scene or the settings later: it is all copies. Models, textures and render targets are pointed to. Whoever
// deletes or changes one calls ThreadManager::WaitFor(EngineThread::Render) first.
struct RenderFrame {
    // Drawn in this order. Another window or target (a preview, a mirror, a second camera) is another view.
    // Views of one kind share that kind's TAA history and post processing textures, so one that is drawn beside the
    // game or the editor view needs a kind of its own.
    std::vector<RenderView> Views;

    ProjectSettings Settings;
    Diligent::TAASettings TAA;

    // Called last on the Render thread, with the back buffer bound: the UI
    std::function<void(Diligent::IDeviceContext*)> DrawOver;

    // The main thread waits until this frame is drawn. For one that works on something the main thread can't copy.
    bool WaitUntilDrawn = false;
};
