#pragma once

#include <cstdint>
#include <memory>
#include <variant>
#include <vector>

// Ensure Unicode Windows API
#ifndef UNICODE
    #define UNICODE
#endif
#define _UNICODE

// Diligent Engine Core
#include "Graphics/GraphicsEngine/interface/EngineFactory.h"
#include "Graphics/GraphicsEngine/interface/RenderDevice.h"
#include "Graphics/GraphicsEngine/interface/DeviceContext.h"
#include "Graphics/GraphicsEngine/interface/SwapChain.h"
#include "Graphics/GraphicsEngineVulkan/interface/EngineFactoryVk.h"

// Diligent Platform Abstraction
#if PLATFORM_WIN32
#    include <windows.h>
#elif PLATFORM_LINUX
#    include "Platforms/Linux/interface/LinuxNativeWindow.h"
#elif PLATFORM_MACOS
#    include "Platforms/Apple/interface/MacNativeWindow.h"
#endif

// Forward declarations for pipelines and objects
#include "Rendering/RendererManager.hpp"
#include "Rendering/Pipelines/BasicLitPipeline.hpp"
#include "Rendering/Pipelines/HybridPipeline.hpp"
#include "Objects/HierarchyObject.hpp"

#include ANITO_EVENT_INCLUDES

using namespace gbe;


//For testing / possible addition
struct WindowResizeArgs : public EventArgs {
    short width;
    short height;

    WindowResizeArgs(short w, short h)
        : width(w), height(h) {}
};

class AnitoTracer_App
{
public:
    AnitoTracer_App();
    ~AnitoTracer_App();

    bool Initialize(HINSTANCE hInstance, int nCmdShow);
    bool Initialize(void* hInstance, int nCmdShow, const std::vector<std::string>& args);
    void Run();
    void Shutdown();

    // Callbacks for the native WindowProc
    void OnResize(short width, short height);
    void OnDestroy();

private:
    bool InitWindow(HINSTANCE hInstance, int nCmdShow);
    bool InitEngine();

    void SubscribeToStandardEvents();
    void InitManagers();

    void Update();
    void Render();
    void UpdateCameraControls();
    void HandleObjectPicking(const Diligent::SwapChainDesc& SCDesc, const class RenderData& renderData);

    //Event handlers
    void HandleInitializeEvent(const gbe::EventArgs* args);
    void HandleRenderStartEvent(const gbe::EventArgs* args);
    void HandleRenderEndEvent(const gbe::EventArgs* args);
    void HandlePlay(const gbe::EventArgs* args);
    void HandleStopPlay(const gbe::EventArgs* args);
    void HandleThreadFailed(const ThreadEventArgs* args);
    void HandleJobFailed(const JobEventArgs* args);
    void HandleAssetLoadFailed(const AssetLoadEventArgs* args);
    void HandleFileLoadFailed(const FileLoadEventArgs* args);

private:
    Diligent::RefCntAutoPtr<Diligent::IRenderDevice>  m_pDevice;
    Diligent::RefCntAutoPtr<Diligent::IDeviceContext> m_pImmediateContext;
    Diligent::RefCntAutoPtr<Diligent::ISwapChain>     m_pSwapChain;

    Diligent::NativeWindow m_NativeWindow;
    bool m_AppRunning;
    bool m_LastMSAAState;

    Diligent::Uint32 m_WindowWidth;
    Diligent::Uint32 m_WindowHeight;

    HierarchyObject::Ref m_MainCam;

    // The project and scene files given on the command line, read on job threads since Initialize and applied by InitManagers
    std::vector<std::uint64_t> m_StartupLoads;

    //Subscription properties
    ScopedSubscription m_OnInitializeSub;
    ScopedSubscription m_OnRenderStartSub;
    ScopedSubscription m_OnRenderEndSub;
    ScopedSubscription m_OnPlaySub;
    ScopedSubscription m_OnStopPlaySub;
    ScopedSubscription m_OnThreadFailedSub;
    ScopedSubscription m_OnJobFailedSub;
    ScopedSubscription m_OnAssetLoadFailedSub;
    ScopedSubscription m_OnProjectLoadFailedSub;
    ScopedSubscription m_OnSceneLoadFailedSub;

    gbe::ScopedSubscription m_OnWindowResizeSub;
    void HandleWindowResizeEvent(const WindowResizeArgs* args);

    Diligent::RenderTarget* m_pGameTarget = nullptr;
    Diligent::RenderTarget* m_pEditorTarget = nullptr;
};