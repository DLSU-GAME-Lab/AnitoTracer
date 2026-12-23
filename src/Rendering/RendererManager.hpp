#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Graphics/GraphicsEngine/interface/RenderDevice.h"
#include "Graphics/GraphicsEngine/interface/DeviceContext.h"
#include "Graphics/GraphicsEngine/interface/SwapChain.h"
#include "Common/interface/RefCntAutoPtr.hpp"

#include "Pipelines/ScenePipeline.hpp"
#include "Pipelines/SkyboxPipeline.hpp"
#include "Pipelines/DebugLinePipeline.hpp"
#include "Pipelines/ParticlePipeline.hpp"
#include "Pipelines/Utils/PostProcessStack.hpp"
#include "Pipelines/Utils/SkyEnvironment.hpp"
#include "Pipelines/PostProcess/TemporalAAPass.hpp"
#include "RenderFrame.hpp"

#include "../UserSettings.hpp"
#include "RendererEvents.hpp"
#include "RenderTarget.hpp"

// Owns the scene pipelines (the selected one for the game view, a deferred one for the editor view) and the passes around them,
// and draws frames: views into the swap chain or render targets, with the UI over them.
//
// The drawing is done by the Render thread (EngineThread::Render). The functions here are for the main thread; what they
// need drawn or rebuilt they hand to the Render thread. SubmitFrame returns while its frame is drawn, everything else waits.
//
// A view is drawn as: skybox -> scene pipeline -> particles -> debug lines -> MSAA resolve -> TAA -> post processing.
// Everything up to post processing draws in the HDR scene format (PipelineUtils::SceneColorFormat). The last post processing
// stage, the display pass, tone maps that into the view's 8-bit target.
class RendererManager {
public:
    static RendererManager& GetInstance() {
        static RendererManager instance;
        return instance;
    }

    RendererManager(const RendererManager&) = delete;
    void operator=(const RendererManager&) = delete;

    void Initialize(Diligent::IRenderDevice* pDevice, Diligent::IDeviceContext* pContext, Diligent::ISwapChain* pSwapChain, bool supportsRayTracing);

    // Has the Render thread draw and show the frame, and returns at once. Waits for the frame before it first, so the main
    // thread is never more than one frame ahead. Raises EVENT_FRAME_RENDERED when it is drawn.
    // The first frame, and one after EVENT_RENDER_CHANGE (the Rendering menu, --renderer) or an MSAA change, builds the
    // pipelines before it is drawn. How long that took goes to the console.
    void SubmitFrame(RenderFrame frame);
    // The back buffer's size and format, to be read while the Render thread presents
    const Diligent::SwapChainDesc& GetBackBufferDesc() const { return m_BackBufferDesc; }

    void OnResize(Diligent::Uint32 width, Diligent::Uint32 height);
    void Shutdown();

    bool IsRayTracingSupported() const { return m_SupportsRayTracing; }
    // True when reflections can show objects on this device, not just the sky (see SceneGeometryPool)
    bool IsReflectionShadingSupported() const;


    Diligent::RenderTarget* CreateRenderTarget(const std::string& name);

private:
    RendererManager() = default;
    ~RendererManager() = default;

    // Only notes the choice: the next frame swaps to it (SyncSettings). That frame knows the scene the passes are built for,
    // and a choice made before the first frame doesn't build everything twice.
    void HandleRendererChangeEvent(const RendererChangeArgs* args);

    // Creates the closest scene pipeline to the requested one that this device and the MSAA setting support,
    // and stores the choice in UserSettings. Call InitializePipelines afterwards. Only affects the game view.
    void SelectScenePipeline(Diligent::PipelineType requested);

    // Main thread, before each frame: applies what changes more than the frame itself. The renderer, the MSAA setting
    // (sample counts are baked into the PSOs) and the sky.
    void SyncSettings(const RenderFrame& frame);
    // On the Render thread: selects the renderer that was asked for, if any, and builds the pipelines for the frame's scene
    void RebuildPipelines(const RenderFrame& frame, bool msaaEnabled);
    void InitializePipelines(const RenderFrame& frame);

    // Rebuilds the sky when the project's sky settings changed (another file, a solid color), then rebinds it
    void SyncSky();
    // Hands the sky cubemap to the skybox pass and the sky lighting cubes to the scene pipelines
    void BindSky();

    // What one view is drawn with. Each view has its own post stack and TAA pass, since both keep per-view textures.
    struct ViewPasses {
        Diligent::ScenePipeline& Scene;
        Diligent::PostProcessStack& PostProcess;
        Diligent::PostProcessView View;
        Diligent::TemporalAAPass* pTAA; // nullptr draws the view without TAA
    };

    // The passes of a kind of view. Another kind of view gets its own here.
    // Game: the renderer selected in the Rendering menu, with post processing (god rays, color correction).
    // Editor: always the deferred renderer, with only the display pass of post processing: exposure and the tone curve when
    // ProjectHDRSettings::apply_to_editor_view is set, no effects or grading (TAA still applies if enabled for it)
    ViewPasses PassesFor(RenderViewKind kind, const RenderFrame& frame);

    // On the Render thread: the views, what is drawn over them, and the present
    void DrawFrame(const RenderFrame& frame);
    void DrawView(const Diligent::FrameTarget& output, const Diligent::RenderData& renderData, const RenderFrame& frame, const ViewPasses& passes);
    void RenderOverlays(const Diligent::FrameTarget& target, const Diligent::RenderData& renderData);
    void ResolveMSAA(Diligent::ITexture* pDestination);

    // Returns &pass when enabled; otherwise drops its history (so turning it back on doesn't blend in a stale frame) and returns nullptr
    static Diligent::TemporalAAPass* SelectTAA(Diligent::TemporalAAPass& pass, bool enabled);
    // Depth for TAA reprojection: the pipeline's own (deferred G-buffers), else the target's when it can be sampled
    static Diligent::ITextureView* GetSceneDepthSRV(const Diligent::ScenePipeline& scenePipeline, const Diligent::FrameTarget& scene);

    Diligent::RefCntAutoPtr<Diligent::IRenderDevice>  m_pDevice;
    Diligent::RefCntAutoPtr<Diligent::IDeviceContext> m_pImmediateContext;
    Diligent::RefCntAutoPtr<Diligent::ISwapChain>     m_pSwapChain;

    Diligent::SwapChainDesc m_BackBufferDesc;
    std::uint64_t m_FrameNumber = 0;

    bool m_SupportsRayTracing = false;
    bool m_MSAAEnabled = false;

    std::optional<Diligent::PipelineType> m_RequestedRenderer;  // Set until the next frame swaps to it
    bool m_PipelinesBuilt = false;

    // Pipelines that were just built, until the frame they were built for is drawn and the time they took is logged
    struct PipelineBuild {
        std::string What;       // "Swapped Deferred -> Hybrid"
        double Seconds = 0.0;
    };
    std::optional<PipelineBuild> m_PipelineBuild;
    // On the Render thread, after the frame is drawn. drawSeconds: how long that took
    void LogPipelineBuild(const RenderFrame& frame, double drawSeconds);

    // Selected renderer, drawing the game view (or the back buffer in release builds)
    std::unique_ptr<Diligent::ScenePipeline> m_pScenePipeline;
    Diligent::PipelineType m_ScenePipelineType = Diligent::PipelineType::BASIC_LIT;

    // Always deferred, drawing the editor view. Not created in release builds, which have no editor view.
    std::unique_ptr<Diligent::ScenePipeline> m_pEditorPipeline;

    // The sky cubemap and the lighting cubes filtered from it, shared by every view
    Diligent::SkyEnvironment m_Sky;
    Diligent::SkyboxPipeline m_SkyboxPipeline;
    Diligent::ParticlePipeline m_ParticlePipeline;
    Diligent::DebugLinePipeline m_DebugLinePipeline;
    Diligent::PostProcessStack m_PostProcess;                   // Game output: god rays, then the display pass with grading
    Diligent::PostProcessStack m_EditorPostProcess{ true };     // Editor view: display pass only

    // Each keeps its view's history. The game one also serves the back buffer in release builds.
    Diligent::TemporalAAPass m_GameTAA;
    Diligent::TemporalAAPass m_EditorTAA;

    // Multisampled scene color/depth, resolved into the view's target after the scene passes
    Diligent::RenderTarget m_MSAATarget{ "MSAA" };

    std::vector<std::unique_ptr<Diligent::RenderTarget>> m_RenderTargets;

    gbe::ScopedSubscription m_OnRendererChangeSub;
};
