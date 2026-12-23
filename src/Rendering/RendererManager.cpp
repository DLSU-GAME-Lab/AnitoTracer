#include "RendererManager.hpp"
#include "Pipelines/Utils/ScenePipelineRegistry.hpp"
#include "SceneConstants.hpp"
#include "../Asset/ProjectLoader.hpp"
#include "../AppState.hpp"
#include "ThreadManager.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <memory>

namespace {
    double SecondsSince(std::chrono::steady_clock::time_point begin)
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    }

    const char* RendererName(Diligent::PipelineType type)
    {
        const Diligent::ScenePipelineInfo* pInfo = Diligent::ScenePipelineRegistry::Find(type);
        return pInfo ? pInfo->DisplayName : "Unknown pipeline";
    }
}

void RendererManager::Initialize(Diligent::IRenderDevice* pDevice, Diligent::IDeviceContext* pContext, Diligent::ISwapChain* pSwapChain, bool supportsRayTracing)
{
    m_pDevice = pDevice;
    m_pImmediateContext = pContext;
    m_pSwapChain = pSwapChain;
    m_SupportsRayTracing = supportsRayTracing;
    m_BackBufferDesc = pSwapChain->GetDesc();
    m_MSAAEnabled = Diligent::UserSettings::GetInstance().GetEnableMSAA();
    Diligent::PipelineUtils::SetMSAAEnabled(m_MSAAEnabled);

    // Initialize pipeline based on the saved user setting
    SelectScenePipeline(Diligent::UserSettings::GetInstance().GetRendererType());

    if (!AppState::isReleaseBuild) {
        m_pEditorPipeline = Diligent::ScenePipelineRegistry::Find(Diligent::PipelineType::DEFERRED)->Create();
    }

    m_OnRendererChangeSub = gbe::ScopedSubscription::Create<RendererChangeArgs>(
        EVENT_RENDER_CHANGE,
        &RendererManager::HandleRendererChangeEvent,
        this
    );
}

bool RendererManager::IsReflectionShadingSupported() const
{
    return m_SupportsRayTracing && ModelManager::GetInstance().GetSceneGeometryPool().IsEnabled();
}

void RendererManager::HandleRendererChangeEvent(const RendererChangeArgs* args)
{
    m_RequestedRenderer = args->targetPipeline;
}

void RendererManager::SelectScenePipeline(Diligent::PipelineType requested)
{
    const Diligent::ScenePipelineInfo& selected = Diligent::ScenePipelineRegistry::Resolve(requested, m_SupportsRayTracing, m_MSAAEnabled);

    if (selected.Type != requested) {
        const Diligent::ScenePipelineInfo* pRequested = Diligent::ScenePipelineRegistry::Find(requested);
        const char* reason = (pRequested && pRequested->RequiresRayTracing && !m_SupportsRayTracing)
            ? "hardware ray tracing is not available"
            : "it does not support MSAA";
        std::cout << "[Warn] " << (pRequested ? pRequested->DisplayName : "Unknown pipeline") << " can't be used because "
            << reason << ". Falling back to " << selected.DisplayName << "." << std::endl;
    }

    Diligent::UserSettings::GetInstance().GetRendererType() = selected.Type;
    if (m_pScenePipeline && m_ScenePipelineType == selected.Type) return;

    m_pScenePipeline = selected.Create();
    m_ScenePipelineType = selected.Type;
    std::cout << "[RendererManager] Using " << selected.DisplayName << "." << std::endl;
}

void RendererManager::InitializePipelines(const RenderFrame& frame)
{
    const auto& SCDesc = m_pSwapChain->GetDesc();

    // Every scene pass draws in the HDR scene format. Only the display pass at the end of each post stack writes the
    // 8-bit targets of the views, which are created with the swap chain's format (the back buffer in release builds).
    const Diligent::TEXTURE_FORMAT sceneFormat = Diligent::PipelineUtils::SceneColorFormat();
    const Diligent::TEXTURE_FORMAT displayFormat = SCDesc.ColorBufferFormat;

    // Every view shows the same scene. Without one (both viewports hidden) the pipeline finds out once it draws.
    if (!frame.Views.empty()) m_pScenePipeline->ExpectScene(frame.Views.front().Data, frame.Settings);
    m_pScenePipeline->InitializePipeline(m_pDevice, m_pSwapChain);
    if (m_pEditorPipeline) m_pEditorPipeline->InitializePipeline(m_pDevice, m_pSwapChain);
    m_DebugLinePipeline.InitializePipeline(m_pDevice, m_pSwapChain);
    m_ParticlePipeline.InitializePipeline(m_pDevice, m_pSwapChain);
    m_SkyboxPipeline.Initialize(m_pDevice, sceneFormat, SCDesc.DepthBufferFormat);
    m_PostProcess.Initialize(m_pDevice, sceneFormat, displayFormat);
    if (m_pEditorPipeline) m_EditorPostProcess.Initialize(m_pDevice, sceneFormat, displayFormat);
    m_GameTAA.Initialize(m_pDevice, sceneFormat);
    m_EditorTAA.Initialize(m_pDevice, sceneFormat);

    // The pipelines above were (re)created, so they need the sky again even when it did not change
    m_Sky.Initialize(m_pDevice);
    SyncSky();
    BindSky();
    m_PipelinesBuilt = true;
}

void RendererManager::SyncSky()
{
    // Only the ray-traced renderers light the scene with the sky, so its lighting cubes are skipped where those can't run
    const ProjectSettings& settings = ProjectLoader::GetProjectSettings();
    if (m_Sky.Update(m_pImmediateContext, settings.sky, ProjectLoader::GetCurrentProjectDir(), m_SupportsRayTracing)) {
        BindSky();
    }
}

void RendererManager::BindSky()
{
    m_SkyboxPipeline.SetCubemap(m_Sky.GetSkySRV());
    if (m_pScenePipeline) m_pScenePipeline->SetSkyLighting(m_Sky.GetIrradianceSRV(), m_Sky.GetSpecularSRV());
    if (m_pEditorPipeline) m_pEditorPipeline->SetSkyLighting(m_Sky.GetIrradianceSRV(), m_Sky.GetSpecularSRV());
}

void RendererManager::RebuildPipelines(const RenderFrame& frame, bool msaaEnabled)
{
    const auto begin = std::chrono::steady_clock::now();

    m_MSAAEnabled = msaaEnabled;
    Diligent::PipelineUtils::SetMSAAEnabled(msaaEnabled);
    if (!msaaEnabled) m_MSAATarget.Release();

    const Diligent::PipelineType previous = m_ScenePipelineType;
    SelectScenePipeline(m_RequestedRenderer.value_or(Diligent::UserSettings::GetInstance().GetRendererType()));
    m_RequestedRenderer.reset();

    const std::string name = RendererName(m_ScenePipelineType);
    std::string what = "Rebuilt " + name;
    if (!m_PipelinesBuilt) what = "Built " + name;
    else if (m_ScenePipelineType != previous) what = std::string("Swapped ") + RendererName(previous) + " -> " + name;

    InitializePipelines(frame);
    m_PipelineBuild = PipelineBuild{ std::move(what), SecondsSince(begin) };
}

void RendererManager::LogPipelineBuild(const RenderFrame& frame, double drawSeconds)
{
    if (!m_PipelineBuild) return;

    const bool drewGame = std::any_of(frame.Views.begin(), frame.Views.end(),
        [](const RenderView& view) { return view.Kind == RenderViewKind::Game; });

    char times[128];
    if (drewGame) {
        std::snprintf(times, sizeof(times), " in %.2f s (passes %.2f s, first frame %.2f s)",
            m_PipelineBuild->Seconds + drawSeconds, m_PipelineBuild->Seconds, drawSeconds);
    }
    else { // the editor viewport has its own renderer
        std::snprintf(times, sizeof(times), " in %.2f s (passes only, the game view is not shown)", m_PipelineBuild->Seconds);
    }
    std::cout << "[RendererManager] " << m_PipelineBuild->What << times << std::endl;
    m_PipelineBuild.reset();
}

void RendererManager::OnResize(Diligent::Uint32 width, Diligent::Uint32 height)
{
    if (!m_pSwapChain) return;

    ThreadManager::GetInstance().RunOn(EngineThread::Render, "resize", [&] {
        // Let the swap chain handle the raw dimensions, then use the actual resolved ones
        m_pSwapChain->Resize(width, height);
        const auto& SCDesc = m_pSwapChain->GetDesc();
        m_BackBufferDesc = SCDesc;

        // Prevent creating 0-sized G-Buffers when minimized or transitioning
        if (SCDesc.Width == 0 || SCDesc.Height == 0) return;

        if (m_pScenePipeline) m_pScenePipeline->OnResize(SCDesc.Width, SCDesc.Height);
        if (m_pEditorPipeline) m_pEditorPipeline->OnResize(SCDesc.Width, SCDesc.Height);
    });
}

void RendererManager::SyncSettings(const RenderFrame& frame)
{
    // Not before the window has a size
    if (!m_PipelinesBuilt && (m_BackBufferDesc.Width == 0 || m_BackBufferDesc.Height == 0)) return;

    const bool msaaEnabled = Diligent::UserSettings::GetInstance().GetEnableMSAA();
    const bool rebuild = !m_PipelinesBuilt || m_RequestedRenderer || msaaEnabled != m_MSAAEnabled;
    const bool skyChanged = !m_Sky.IsUpToDate(ProjectLoader::GetProjectSettings().sky, ProjectLoader::GetCurrentProjectDir(), m_SupportsRayTracing);
    if (!rebuild && !skyChanged) return;

    ThreadManager::GetInstance().RunOn(EngineThread::Render, "apply render settings", [&] {
        if (rebuild) RebuildPipelines(frame, msaaEnabled);
        SyncSky();
    });
}

void RendererManager::SubmitFrame(RenderFrame frame)
{
    ThreadManager& threads = ThreadManager::GetInstance();

    // From here until the frame is posted nothing is being drawn, so the renderer's state can be read and changed
    threads.WaitFor(EngineThread::Render);
    SyncSettings(frame);
    m_BackBufferDesc = m_pSwapChain->GetDesc();

    const bool wait = frame.WaitUntilDrawn;
    const std::uint64_t number = ++m_FrameNumber;
    threads.PostTo(EngineThread::Render, "draw frame", [this, number, frame = std::move(frame)] {
        const auto begin = std::chrono::steady_clock::now();
        DrawFrame(frame);
        const double seconds = SecondsSince(begin);
        LogPipelineBuild(frame, seconds);
        ThreadManager::GetInstance().QueueEvent(EVENT_FRAME_RENDERED, std::make_unique<FrameEventArgs>(number, seconds, frame.Views.size()));
    });
    if (wait) threads.WaitFor(EngineThread::Render);
}

void RendererManager::DrawFrame(const RenderFrame& frame)
{
    const Diligent::FrameTarget backBuffer{ m_pSwapChain->GetCurrentBackBufferRTV(), m_pSwapChain->GetDepthBufferDSV(), m_BackBufferDesc.Width, m_BackBufferDesc.Height };
    const bool hasBackBuffer = backBuffer.Width != 0 && backBuffer.Height != 0; // not while minimized
    bool backBufferDrawn = false;

    for (const RenderView& view : frame.Views) {
        if (view.Kind == RenderViewKind::Editor && !m_pEditorPipeline) continue;

        if (view.pTarget) {
            if (view.pTarget->IsValid()) DrawView(view.pTarget->AsFrameTarget(), view.Data, frame, PassesFor(view.Kind, frame));
        }
        else if (hasBackBuffer) {
            DrawView(backBuffer, view.Data, frame, PassesFor(view.Kind, frame));
            backBufferDrawn = true;
        }
    }

    // Bound for what is drawn over it, and with a clean background if no view filled it
    backBuffer.Bind(m_pImmediateContext);
    if (!backBufferDrawn) {
        const float clearColor[] = { 0.1f, 0.1f, 0.1f, 1.0f };
        backBuffer.Clear(m_pImmediateContext, clearColor);
    }

    if (frame.DrawOver) frame.DrawOver(m_pImmediateContext);
    m_pSwapChain->Present(1);
}

RendererManager::ViewPasses RendererManager::PassesFor(RenderViewKind kind, const RenderFrame& frame)
{
    Diligent::PostProcessView view;
    switch (kind) {
    case RenderViewKind::Editor:
        // No effects or grading, so the editor shows the scene as lit and stays cheap: one extra full-screen pass
        view.Effects = false;
        view.ToneMap = frame.Settings.hdr.apply_to_editor_view && !m_pEditorPipeline->OutputsDisplayColor();
        return { *m_pEditorPipeline, m_EditorPostProcess, view, SelectTAA(m_EditorTAA, frame.TAA.Enabled && frame.TAA.ApplyToEditorView) };

    case RenderViewKind::Game:
    default:
        view.Effects = true;
        // Stylized renderers output their final colors, so only renderers that output scene light are tone mapped
        view.ToneMap = !m_pScenePipeline->OutputsDisplayColor();
        return { *m_pScenePipeline, m_PostProcess, view, SelectTAA(m_GameTAA, frame.TAA.Enabled) };
    }
}

Diligent::TemporalAAPass* RendererManager::SelectTAA(Diligent::TemporalAAPass& pass, bool enabled)
{
    if (enabled) return &pass;
    pass.ResetHistory();
    return nullptr;
}

Diligent::ITextureView* RendererManager::GetSceneDepthSRV(const Diligent::ScenePipeline& scenePipeline, const Diligent::FrameTarget& scene)
{
    if (Diligent::ITextureView* pSRV = scenePipeline.GetDepthSRV()) return pSRV;
    if (!scene.pDSV) return nullptr;

    // The swap chain's and multisampled depth buffers can't be sampled
    Diligent::ITexture* pDepth = scene.pDSV->GetTexture();
    const Diligent::TextureDesc& desc = pDepth->GetDesc();
    if (desc.SampleCount > 1 || (desc.BindFlags & Diligent::BIND_SHADER_RESOURCE) == 0) return nullptr;
    return pDepth->GetDefaultView(Diligent::TEXTURE_VIEW_SHADER_RESOURCE);
}

void RendererManager::DrawView(const Diligent::FrameTarget& output, const Diligent::RenderData& renderData, const RenderFrame& frame, const ViewPasses& passes)
{
    const ProjectSettings& settings = frame.Settings;
    Diligent::ScenePipeline& scenePipeline = passes.Scene;
    Diligent::TemporalAAPass* pTAA = passes.pTAA;

    // Each active post effect renders into its own HDR intermediate texture: scene -> god rays -> display pass -> output.
    // The display pass always runs, so the scene never draws into the 8-bit output directly.
    Diligent::ITextureView* pSceneRTV = passes.PostProcess.Begin(settings, renderData, passes.View, output.pRTV, output.Width, output.Height);

    // TAA resolves into where the scene would have gone, so the scene passes draw into its input with a jittered camera instead.
    // Post effects still get the unjittered renderData, since they run on the resolved image.
    Diligent::ITextureView* pTAAOutputRTV = pSceneRTV;
    Diligent::RenderData jitteredData;
    const Diligent::RenderData* pSceneData = &renderData;
    if (pTAA) {
        if (Diligent::ITextureView* pTAAInputRTV = pTAA->Begin(frame.TAA, renderData.ViewMatrix, renderData.ProjectionMatrix, output.Width, output.Height)) {
            pSceneRTV = pTAAInputRTV;
            jitteredData = renderData;
            jitteredData.ProjectionMatrix = pTAA->GetJitteredProjection();
            jitteredData.ProjectionJitter = pTAA->GetJitter();
            // TAA averages frames, so ray-traced shadows, AO and fog can change their sample pattern every frame
            // (0 means "keep still", so skip it if the counter ever wraps)
            jitteredData.NoiseFrame = pTAA->GetFrameIndex() != 0 ? pTAA->GetFrameIndex() : 1;
            pSceneData = &jitteredData;
        }
        else {
            pTAA = nullptr;
        }
    }

    // With MSAA the scene passes draw into the multisampled target (matching the PSOs' sample count), resolved into pSceneRTV after
    Diligent::FrameTarget scene{ pSceneRTV, output.pDSV, output.Width, output.Height };
    if (m_MSAAEnabled) {
        m_MSAATarget.Create(m_pDevice, output.Width, output.Height, Diligent::PipelineUtils::SceneColorFormat(), m_BackBufferDesc.DepthBufferFormat, Diligent::PipelineUtils::GetMSAASampleCount());
        scene = m_MSAATarget.AsFrameTarget();
    }

    const float clearColor[] = { 0.1f, 0.15f, 0.25f, 1.0f };
    scene.Bind(m_pImmediateContext);
    scene.Clear(m_pImmediateContext, clearColor);

    const Diligent::FogConstants fogConstants = Diligent::BuildFogConstants(settings.fog, pSceneData->NoiseFrame);
    m_SkyboxPipeline.UpdateFogConstants(m_pImmediateContext, fogConstants);
    m_SkyboxPipeline.Render(m_pImmediateContext, *pSceneData, Diligent::BuildSkyboxConstants(settings.sky));

    // Must use pSceneData: with TAA on it carries the jittered projection, which the skybox and overlays draw with too
    scenePipeline.Render(m_pImmediateContext, *pSceneData, scene, settings, fogConstants);

    RenderOverlays(scene, *pSceneData);

    if (m_MSAAEnabled) ResolveMSAA(pSceneRTV->GetTexture());

    if (pTAA) pTAA->Resolve(m_pImmediateContext, GetSceneDepthSRV(scenePipeline, scene), scenePipeline.GetVelocitySRV(), pTAAOutputRTV);

    passes.PostProcess.Apply(m_pImmediateContext);
}

void RendererManager::RenderOverlays(const Diligent::FrameTarget& target, const Diligent::RenderData& renderData)
{
    if (!renderData.Particles.empty()) {
        target.Bind(m_pImmediateContext);
        m_ParticlePipeline.RenderParticles(m_pImmediateContext, renderData);
    }

    if (!renderData.DebugLines.empty()) {
        target.Bind(m_pImmediateContext);
        m_DebugLinePipeline.StartFrameRender(m_pImmediateContext, renderData);
        m_DebugLinePipeline.RenderLines(m_pImmediateContext, renderData.DebugLines);
    }
}

void RendererManager::ResolveMSAA(Diligent::ITexture* pDestination)
{
    Diligent::ResolveTextureSubresourceAttribs ResolveAttribs;
    ResolveAttribs.SrcTextureTransitionMode = Diligent::RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
    ResolveAttribs.DstTextureTransitionMode = Diligent::RESOURCE_STATE_TRANSITION_MODE_TRANSITION;

    m_pImmediateContext->ResolveTextureSubresource(m_MSAATarget.GetColorTexture(), pDestination, ResolveAttribs);
}

void RendererManager::Shutdown()
{
    m_MSAATarget.Release();
    m_pSwapChain.Release();
    m_pImmediateContext.Release();
    m_pDevice.Release();
}

Diligent::RenderTarget* RendererManager::CreateRenderTarget(const std::string& name)
{
    auto rt = std::make_unique<Diligent::RenderTarget>(name);
    Diligent::RenderTarget* ptr = rt.get();
    m_RenderTargets.push_back(std::move(rt));
    return ptr;
}
