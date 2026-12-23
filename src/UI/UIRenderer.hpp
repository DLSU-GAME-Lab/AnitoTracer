#pragma once

#include <memory>
#include <vector>

#include <imgui.h>

#include "Graphics/GraphicsEngine/interface/DeviceContext.h"
#include "Imgui/interface/ImGuiImplDiligent.hpp"

namespace Diligent {

    // ImGui's part of a frame, divided over the engine threads:
    //   NewFrame   Main: reads the mouse and keyboard, which belong to the thread that owns the window
    //   (panels)   UI
    //   (game UI)  Game UI: what scripts draw in "on GUI", over the panels
    //   Finish     UI, or Game UI in a build without the editor: ends the frame and copies what is to be drawn
    //   Draw       Render: draws the copy, while ImGui is already busy with the next frame
    // Only one frame may be between Finish and Draw's end. RendererManager::SubmitFrame sees to that: the next Finish comes
    // before it, so there are two copies in turn.
    class UIRenderer final : public ImGuiImplDiligent {
    public:
        UIRenderer(const ImGuiDiligentCreateInfo& createInfo, void* nativeWindow);
        ~UIRenderer() override;

        void NewFrame(Uint32 width, Uint32 height, SURFACE_TRANSFORM transform) override;
        void Finish();
        // The finished frame. Good until the Finish after the next one
        struct Frame;
        Frame* GetFinished() const { return m_pFinished; }
        void Draw(IDeviceContext* pContext, Frame& frame);

        struct Frame {
            ImDrawData drawData;
            std::vector<std::unique_ptr<ImDrawList>> lists; // kept, so that their memory is used again
            // ImGui changed a texture of its own (new letters in the font). Drawing uploads it, which ImGui has to wait for
            bool updatesTextures = false;
        };

    private:
        Uint32 m_Width = 0;
        Uint32 m_Height = 0;

        Frame m_Frames[2];
        Frame* m_pFinished = nullptr;
    };

}
