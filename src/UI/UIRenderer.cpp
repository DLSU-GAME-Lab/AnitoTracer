#include "UIRenderer.hpp"

#include <algorithm>

#include "Imgui/interface/ImGuiDiligentRenderer.hpp"
#include "ThreadManager.hpp"

#if PLATFORM_WIN32
#include <windows.h>
#include "ThirdParty/imgui/backends/imgui_impl_win32.h"
#endif

namespace Diligent {

    namespace {
        using SetImeData = void (*)(ImGuiContext*, ImGuiViewport*, ImGuiPlatformImeData*);
        SetImeData s_SetImeData = nullptr;

        // Tells Windows where text is typed, for languages that need an input window. Only the window's own thread can.
        void SetImeDataOnMain(ImGuiContext* pContext, ImGuiViewport* pViewport, ImGuiPlatformImeData* pData)
        {
            ThreadManager::GetInstance().RunOn(EngineThread::Main, "place the input window", [=] { s_SetImeData(pContext, pViewport, pData); });
        }
    }

    UIRenderer::UIRenderer(const ImGuiDiligentCreateInfo& createInfo, void* nativeWindow)
        : ImGuiImplDiligent(createInfo) // creates the ImGui context
    {
#if PLATFORM_WIN32
        ImGui_ImplWin32_Init(nativeWindow);
#else
        (void)nativeWindow;
#endif

        ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
        if (platform.Platform_SetImeDataFn) {
            s_SetImeData = platform.Platform_SetImeDataFn;
            platform.Platform_SetImeDataFn = &SetImeDataOnMain;
        }
    }

    UIRenderer::~UIRenderer()
    {
#if PLATFORM_WIN32
        ImGui_ImplWin32_Shutdown();
#endif
    }

    void UIRenderer::NewFrame(Uint32 width, Uint32 height, SURFACE_TRANSFORM transform)
    {
        if (width != m_Width || height != m_Height) {
            ThreadManager::GetInstance().WaitFor(EngineThread::Render); // Draw reads the size
            m_Width = width;
            m_Height = height;
            m_pRenderer->NewFrame(width, height, transform);
        }
#if PLATFORM_WIN32
        ImGui_ImplWin32_NewFrame();
#endif
        ImGui::NewFrame();
    }

    void UIRenderer::Finish()
    {
        ImGui::Render();
        const ImDrawData& source = *ImGui::GetDrawData();

        m_pFinished = m_pFinished == &m_Frames[0] ? &m_Frames[1] : &m_Frames[0];
        Frame& frame = *m_pFinished;

        frame.updatesTextures = source.Textures && std::any_of(source.Textures->begin(), source.Textures->end(),
            [](const ImTextureData* pTexture) { return pTexture->Status != ImTextureStatus_OK; });

        frame.drawData = source;
        if (!frame.updatesTextures) frame.drawData.Textures = nullptr; // nothing to do, and ImGui may change them meanwhile

        for (int index = 0; index < source.CmdLists.Size; ++index) {
            // Without shared data the copy is nobody's but ours: ImGui goes through the lists it knows when a font changes
            if (index == static_cast<int>(frame.lists.size())) frame.lists.push_back(std::make_unique<ImDrawList>(nullptr));

            ImDrawList& copy = *frame.lists[index];
            const ImDrawList& list = *source.CmdLists[index];
            copy.CmdBuffer = list.CmdBuffer;
            copy.IdxBuffer = list.IdxBuffer;
            copy.VtxBuffer = list.VtxBuffer;
            copy.Flags = list.Flags;

            // A command points to ImGui's record of its texture. Once the texture exists, what is in there will do
            if (!frame.updatesTextures) {
                for (ImDrawCmd& command : copy.CmdBuffer) {
                    if (command.TexRef._TexData) command.TexRef = ImTextureRef(command.GetTexID());
                }
            }
            frame.drawData.CmdLists[index] = &copy;
        }
    }

    void UIRenderer::Draw(IDeviceContext* pContext, Frame& frame)
    {
        m_pRenderer->RenderDrawData(pContext, &frame.drawData);
    }

}
