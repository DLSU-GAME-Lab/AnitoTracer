#include "AnitoTracer_App.hpp"

#include <iostream>

#include "Imgui/interface/ImGuiImplWin32.hpp"
#include "Imgui/interface/ImGuiDiligentRenderer.hpp"
#include "Imgui/interface/ImGuiImplDiligent.hpp"
#include "imgui.h"

#include "UI/GUIManager.hpp"
#include "Rendering/Shaders/ShaderManager.hpp"
#include "Rendering/Models/ModelManager.hpp"
#include "Objects/HierarchyManager.hpp"
#include "Objects/ObjectFactory.hpp"
#include "Objects/Components/Particles/ParticleGather.hpp"
#include "UserSettings.hpp"
#include "UI/ObjectPicker.hpp"
#include "Asset/AssetPipeline.hpp"
#include "InputSystem.hpp"

#include "ObjectSystems/Event/Example/Print_OnSceneLoad.hpp"
#include "ObjectSystems/Event/Example/Print_OnObjectAny.hpp"
#include "ObjectSystems/Event/Example/PlayerInput.hpp"
#include "Asset/ProjectLoader.hpp"
#include "ScriptRegistry.hpp"
#include "ScriptModule.hpp"
#include "ScriptBuildDriver.hpp"
#include "ThreadManager.hpp"
#include "AssetJobLoader.hpp"
#include "Asset/ProjectSceneLoadManager.hpp"

#include "AppConfig.hpp"
#include "AppState.hpp"
#include "Input/ImguiBridge.hpp"

#include "UI/CursorManager.hpp"
#include "Objects/Components/Camera/EditorCamera.hpp"

#include ANITO_EVENT_INCLUDES
#include ANITO_COMPONENT_INCLUDES

#include "AssignableEvent/MethodRegistry.hpp"
#include "AssignableEvent/AssignableEvent.hpp"

#include "PropertyDrawers/objectref_drawer.hpp"
#include "PropertyDrawers/event_drawer.hpp"

#include "ObjectSystems/Scene/SceneManager.hpp"

#include "ObjectSystems/Event/Example/Print_OnSceneLoad.hpp"

#include "Physics/PhysicsEngine.hpp"

#include ANITO_EVENT_INCLUDES

using namespace Diligent;

// Global pointer required for the static WindowProc to route messages back to the class instance.
static AnitoTracer_App* g_pAppInstance = nullptr;

#if PLATFORM_WIN32
// The messages that arrive while the main thread waits for another one and that must not get lost.
// Input isn't among them: it stays in the queue until the main thread asks for it.
static bool IsKeptForLater(UINT message)
{
    switch (message)
    {
    case WM_SIZE:
    case WM_ACTIVATE:
    case WM_ACTIVATEAPP:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_INPUTLANGCHANGE:
        return true;
    default:
        return false;
    }
}

LRESULT CALLBACK EngineWindowProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    // Another thread is using the engine and ImGui, and this one waits for it: handle the message in the next frame
    ThreadManager& threads = ThreadManager::GetInstance();
    if (!threads.HasEngineAccess())
    {
        if (IsKeptForLater(message))
            threads.PostToMainThread("window message", [=] { EngineWindowProc(hWnd, message, wParam, lParam); });
        return DefWindowProc(hWnd, message, wParam, lParam);
    }

    if (message == WM_LBUTTONDOWN)
    {
        CursorManager::GetInstance().OnMouseButtonDown();
    }

    if (ImGui::GetCurrentContext() != nullptr)
    {
        extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
        if (ImGui_ImplWin32_WndProcHandler(hWnd, message, wParam, lParam))
            return true;
    }

    switch (message)
    {
    case WM_ACTIVATEAPP:
        CursorManager::GetInstance().OnFocusChanged(wParam != FALSE);
        return 0;
    case WM_ACTIVATE:
        CursorManager::GetInstance().OnFocusChanged(LOWORD(wParam) != WA_INACTIVE);
        return 0;
    case WM_SIZE:
        if (g_pAppInstance)
        {
            short width = LOWORD(lParam);
            short height = HIWORD(lParam);
            g_pAppInstance->OnResize(width, height);
        }
        return 0;
    case WM_DESTROY:
        if (g_pAppInstance)
        {
            g_pAppInstance->OnDestroy();
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hWnd, message, wParam, lParam);
}
#endif

AnitoTracer_App::AnitoTracer_App()
    : m_AppRunning(true)
    , m_LastMSAAState(false)
    , m_WindowWidth(1280)
    , m_WindowHeight(720)
{
    g_pAppInstance = this;
}

AnitoTracer_App::~AnitoTracer_App()
{
    g_pAppInstance = nullptr;
}

bool AnitoTracer_App::Initialize(HINSTANCE hInstance, int nCmdShow)
{
    // AppConfig is only consulted here; all runtime checks use AppState from now on.
    AppState::isReleaseBuild = AppConfig::release;
    AppState::isPlaying = AppConfig::release;

    SubscribeToStandardEvents();

    // Before anything that might hand work to another thread. This thread becomes the main thread.
    ThreadManager::GetInstance().Initialize(0, !AppConfig::single_thread);

    // The project and scene files are read and parsed on the job threads while the window and the device are made;
    // InitManagers applies them, project first. They go first: they are small, and everything else waits for them.
    if (!AppConfig::entry_project.empty()) {
        m_StartupLoads.push_back(ProjectLoader::BeginLoadProject(AppConfig::entry_project));
    }
    if (!AppConfig::entry_scene.empty()) {
        m_StartupLoads.push_back(ProjectLoader::BeginLoadSceneFile(AppConfig::entry_scene));
    }

    // The models' files are read and their textures decoded on the job threads meanwhile too.
    // The same paths InitManagers loads from, so what is prepared here is what it finds.
    AssetPipeline::PrefetchFolder("Assets");
    if (!AppConfig::entry_project.empty()) {
        AssetPipeline::PrefetchFolder(std::filesystem::absolute(AppConfig::entry_project).lexically_normal().parent_path());
    }

    if (!InitWindow(hInstance, nCmdShow)) return false;
    if (!InitEngine()) return false;

    InitManagers();

    m_LastMSAAState = UserSettings::GetInstance().GetEnableMSAA();

    //Dispatch with empty EventArgs
    EventSystem::DispatchTo(EVENT_ON_APP_INITIALIZE, std::make_unique<EventArgs>());

    if(AppConfig::renderer >=  0){
        Diligent::PipelineType chosen = static_cast<Diligent::PipelineType>(AppConfig::renderer);

        gbe::EventSystem::DispatchTo(
                        EVENT_RENDER_CHANGE,
                        std::make_unique<RendererChangeArgs>(chosen)
                    );
    }

    return true;
}

bool AnitoTracer_App::Initialize(void* hInstance, int nCmdShow, const std::vector<std::string>& args)
{
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-release" || args[i] == "--release") {
            AppConfig::release = true;
        }
        else if ((args[i] == "--project" || args[i] == "-project") && (i + 1 < args.size())) {
            AppConfig::entry_project = args[++i]; // Read the path and skip to next token
        }
        else if ((args[i] == "--scene" || args[i] == "-scene") && (i + 1 < args.size())) {
            AppConfig::entry_scene = args[++i]; // Read the path and skip to next token
        }
        else if ((args[i] == "--renderer" || args[i] == "-renderer") && (i + 1 < args.size())) {
            AppConfig::renderer= std::stoi(args[++i]); // Read the path and skip to next token
        }
        else if (args[i] == "--single-thread" || args[i] == "-single-thread") {
            AppConfig::single_thread = true;
        }
    }

    return AnitoTracer_App::Initialize(static_cast<HINSTANCE>(hInstance), nCmdShow);
}

bool AnitoTracer_App::InitWindow(HINSTANCE hInstance, int nCmdShow)
{
#if PLATFORM_WIN32
    HMODULE hDXC = LoadLibraryW(L"spv_dxcompiler.dll");
    if (!hDXC) {
        DWORD err = GetLastError();
        std::cout << "Failed to load spv_dxcompiler.dll. Error Code: " << err << std::endl;
    }
    else {
        std::cout << "Successfully loaded spv_dxcompiler.dll!" << std::endl;
        FreeLibrary(hDXC);
    }

    WNDCLASSEXW wcex = { sizeof(WNDCLASSEXW) };
    wcex.style = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc = EngineWindowProc;
    wcex.hInstance = hInstance;
    wcex.hCursor = LoadCursor(NULL, IDC_ARROW);
    wcex.lpszClassName = L"DiligentVulkanImGuiWindow";
    RegisterClassExW(&wcex);

    HWND hWnd = CreateWindowW(L"DiligentVulkanImGuiWindow", L"AnitoTracer - Diligent Vulkan + ImGui",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        (int)m_WindowWidth, (int)m_WindowHeight, nullptr, nullptr, hInstance, nullptr);

    if (!hWnd) return false;

    ShowWindow(hWnd, nCmdShow);
    m_NativeWindow.hWnd = hWnd;
    CursorManager::GetInstance().Initialize(hWnd);
    return true;
#else
#error Platform window creation logic must be declared for non-Windows builds.
    return false;
#endif

}

bool AnitoTracer_App::InitEngine()
{
    IEngineFactoryVk* pFactoryVk = Diligent::LoadAndGetEngineFactoryVk();
    EngineVkCreateInfo engineCI;
    engineCI.Features.RayTracing = Diligent::DEVICE_FEATURE_STATE_OPTIONAL;
    // Lets a shader pick a texture out of an array per pixel, which reflection rays need to shade whatever they hit
    // (SceneGeometryPool). Without it reflections show the sky only.
    engineCI.Features.ShaderResourceRuntimeArrays = Diligent::DEVICE_FEATURE_STATE_OPTIONAL;

#if defined(_DEBUG) || defined(DEBUG)
    // Enable the Vulkan validation layer in debug builds so driver-specific
    // usage errors (invalid buffer alignment, resource state, RT feature
    // misuse, etc.) surface as explicit messages instead of silently
    // producing incorrect rendering on some GPUs/drivers.
    engineCI.EnableValidation = true;
#endif

    SwapChainDesc swapChainDesc;
    swapChainDesc.Width = m_WindowWidth;
    swapChainDesc.Height = m_WindowHeight;

    pFactoryVk->CreateDeviceAndContextsVk(engineCI, &m_pDevice, &m_pImmediateContext);
    pFactoryVk->CreateSwapChainVk(m_pDevice, m_pImmediateContext, swapChainDesc, m_NativeWindow, &m_pSwapChain);

    const GraphicsAdapterInfo& AdapterInfo = m_pDevice->GetAdapterInfo();
    std::cout << "[Info] GPU Adapter: " << AdapterInfo.Description
        << " (VendorId=0x" << std::hex << AdapterInfo.VendorId << std::dec << ")" << std::endl;

    bool bSupportsRayTracing = (m_pDevice->GetDeviceInfo().Features.RayTracing == Diligent::DEVICE_FEATURE_STATE_ENABLED);

    //For testing
    //bSupportsRayTracing = false;
    ModelManager::GetInstance().Initialize(m_pDevice, m_pImmediateContext, bSupportsRayTracing);
    RendererManager::GetInstance().Initialize(m_pDevice, m_pImmediateContext, m_pSwapChain, bSupportsRayTracing);

    return true;
}

void AnitoTracer_App::SubscribeToStandardEvents()
{
    m_OnInitializeSub = ScopedSubscription::Create<EventArgs>(
        EVENT_ON_APP_INITIALIZE,
        &AnitoTracer_App::HandleInitializeEvent,
        this
    );

    m_OnRenderStartSub = ScopedSubscription::Create<EventArgs>(
        EVENT_RENDER_START,
        &AnitoTracer_App::HandleRenderStartEvent,
        this
    );

    m_OnRenderEndSub = ScopedSubscription::Create<EventArgs>(
        EVENT_RENDER_END,
        &AnitoTracer_App::HandleRenderEndEvent,
        this
    );

    m_OnWindowResizeSub = gbe::ScopedSubscription::Create<WindowResizeArgs>(
        "EVENT_ONWINDOWRESIZE", //For testing
        &AnitoTracer_App::HandleWindowResizeEvent,
        this
    );

    m_OnPlaySub = gbe::ScopedSubscription::Create<EventArgs>(
        EVENT_ON_APP_PLAY,
        &AnitoTracer_App::HandlePlay,
        this
    );

    m_OnStopPlaySub = gbe::ScopedSubscription::Create<EventArgs>(
        EVENT_ON_APP_STOPPLAY,
        &AnitoTracer_App::HandleStopPlay,
        this
    );

    m_OnThreadFailedSub = ScopedSubscription::Create<ThreadEventArgs>(
        EVENT_THREAD_FAILED,
        &AnitoTracer_App::HandleThreadFailed,
        this
    );

    m_OnJobFailedSub = ScopedSubscription::Create<JobEventArgs>(
        EVENT_JOB_FAILED,
        &AnitoTracer_App::HandleJobFailed,
        this
    );

    m_OnAssetLoadFailedSub = ScopedSubscription::Create<AssetLoadEventArgs>(
        EVENT_ASSET_LOAD_FAILED,
        &AnitoTracer_App::HandleAssetLoadFailed,
        this
    );

    m_OnProjectLoadFailedSub = ScopedSubscription::Create<FileLoadEventArgs>(
        EVENT_PROJECT_LOAD_FAILED,
        &AnitoTracer_App::HandleFileLoadFailed,
        this
    );

    m_OnSceneLoadFailedSub = ScopedSubscription::Create<FileLoadEventArgs>(
        EVENT_SCENE_LOAD_FAILED,
        &AnitoTracer_App::HandleFileLoadFailed,
        this
    );
}

void AnitoTracer_App::InitManagers()
{

    Diligent::ShaderManager::GetInstance().Initialize(m_pDevice, "Shaders");
    //ModelManager::GetInstance().Initialize(m_pDevice, m_pImmediateContext);
    
    AssetPipeline::IncludeFolder("Assets");

    ScriptRegistry::GetInstance().Initialize();

    // Applied here, where they always were: after the shaders, the assets folder and the scripts are ready
    for (const std::uint64_t id : m_StartupLoads) {
        ProjectLoader::WaitForLoad(id);
    }
    m_StartupLoads.clear();

    ObjectFactory& objFactory = ObjectFactory::GetInstance();
    m_MainCam = objFactory.CreateRootCameraObject("Main Camera");
    m_MainCam.GetPtr()->GetTransform()->SetPosition(glm::vec3(0, 0, -10.f));

    //Create Render Targets
    m_pGameTarget = RendererManager::GetInstance().CreateRenderTarget("GameView");
    m_pEditorTarget = RendererManager::GetInstance().CreateRenderTarget("EditorView");

    PlayerInput::RegisterDefaultKeybinds();
}

void AnitoTracer_App::OnResize(short width, short height)
{
    gbe::EventSystem::DispatchTo(
        "EVENT_ONWINDOWRESIZE", //For testing
        std::make_unique<WindowResizeArgs>(width, height)
    );
}

void AnitoTracer_App::OnDestroy()
{
    // The window is about to go, and frames may still be on their way to it. The driver waits a second for those it can't
    // show any more.
    ThreadManager::GetInstance().WaitFor(EngineThread::Render);
    if (m_pDevice) m_pDevice->IdleGPU();
    m_AppRunning = false;
}

void AnitoTracer_App::Run()
{
    //LifeCycle objects
    Print_OnSceneLoad print_OnSceneLoad; //test
    Print_OnObjectAny print_OnObjectAny; //test

    while (m_AppRunning)
    {
        Update();
        if (!m_AppRunning) break;
        Render();
    }
}

void AnitoTracer_App::Update()
{
#if PLATFORM_WIN32
    MSG msg;
    while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
#endif

    if (!m_AppRunning) return;

    // Work and events handed over by other threads
    ThreadManager::GetInstance().PumpMainThread();
    // Applies a project or scene file that a job thread has finished reading, one a frame
    ProjectSceneLoadManager::GetInstance().Pump();

    const auto projectDirectory = ProjectLoader::GetCurrentProjectDir();
    // Drive the live-script pipeline from the editor update: discover source, build generated C++,
    // then poll the module so successful builds become active without restarting the editor.
    ScriptRegistry::GetInstance().SetProjectDirectory(projectDirectory);
    ScriptRegistry::GetInstance().Refresh();
    ScriptBuildDriver::GetInstance().SetProjectDirectory(projectDirectory);
    ScriptBuildDriver::GetInstance().Poll();
    ScriptModule::GetInstance().SetModulePath(projectDirectory.empty()
        ? std::filesystem::path{}
        : projectDirectory / "Library" / "Scripts" / "Scripts.dll");
    ScriptModule::GetInstance().Poll();

    const SwapChainDesc SCDesc = RendererManager::GetInstance().GetBackBufferDesc();
    GUIManager& imguiManager = GUIManager::GetInstance();

    if (!imguiManager.IsInitialized() && SCDesc.Width > 0 && SCDesc.Height > 0)
    {
        imguiManager.Initialize(m_pDevice, SCDesc, m_NativeWindow);

        imguiManager.RegisterViewportPanels(
            [this]() { return m_pGameTarget ? m_pGameTarget->GetSRV() : nullptr; },
            [this]() { return m_pEditorTarget ? m_pEditorTarget->GetSRV() : nullptr; }
        );
    }

    if (!imguiManager.IsInitialized() || !(SCDesc.Width > 0 && SCDesc.Height > 0))
    {
        return;
    }

    if (!AppState::isReleaseBuild)
    {
        // Both views render at the resolution picked in the viewport panels / User Settings, independent of the window size
        const RenderResolution& resolution = UserSettings::GetInstance().GetResolution();
        // The game view is shown with the colors a player gets (shownInUI, see RenderTarget::Create)
        m_pGameTarget->Create(m_pDevice, resolution.Width, resolution.Height, SCDesc.ColorBufferFormat, SCDesc.DepthBufferFormat, 1, true);
        m_pEditorTarget->Create(m_pDevice, resolution.Width, resolution.Height, SCDesc.ColorBufferFormat, SCDesc.DepthBufferFormat);
    }

    //============//TIME//============//
    static double s_LastTime = ImGui::GetTime();
	double currentTime = ImGui::GetTime();
	float deltaTime = static_cast<float>(currentTime - s_LastTime);
	s_LastTime = currentTime;

    auto transform = SCDesc.PreTransform;
    if (transform == SURFACE_TRANSFORM_OPTIMAL)
        transform = SURFACE_TRANSFORM_IDENTITY;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(SCDesc.Width), static_cast<float>(SCDesc.Height));

    imguiManager.NewFrame(SCDesc.Width, SCDesc.Height, transform);
    //UpdateCameraControls();

    if (!AppState::isReleaseBuild) {
        imguiManager.DrawUI(m_AppRunning);

        // Debug: Display the rendered Game Target fullscreen
        //if (m_pEditorTarget && m_pEditorTarget->GetSRV()) {
        //    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        //    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        //    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        //    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

        //    // Create a borderless, non-interactable window that sits in the background
        //    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
        //        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
        //        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoBringToFrontOnFocus;

        //    ImGui::Begin("DebugFullScreenTarget", nullptr, flags);

        //    // Diligent's ImGui implementation accepts ITextureView* cast to ImTextureID
        //    ImGui::Image(reinterpret_cast<ImTextureID>(m_pEditorTarget->GetSRV()), ImGui::GetIO().DisplaySize);

        //    ImGui::End();
        //    ImGui::PopStyleVar(2);
        //}
    }
        

    //===============//EVENTS//===============//
    SceneManager::GetInstance().ProcessPendingSceneChange();

    // Every submesh of a model that has several gets a node in the hierarchy. Editor only: a scene that plays is the scene as saved.
    if (!AppState::isPlaying) {
        HierarchyManager::GetInstance().SyncSubMeshNodes();
    }

    ForwardImGuiInputToSystem();
    gbe::InputSystem::Update();

    if (!AppState::isPlaying){
        //Editor update
        HierarchyManager::GetInstance().DispatchEvent<EditorUpdateTrigger>(deltaTime); //test delta frame
    }
    if (AppState::isPlaying){
        HierarchyManager::GetInstance().DispatchEvent<UpdateTrigger>(0.016f); //test delta frame
        imguiManager.DrawGameUI(deltaTime);
        {
            const auto& physicsSettings = ProjectLoader::GetProjectSettings().physics;
            const glm::vec3 desiredGravity = physicsSettings.gravity_enabled
                ? glm::vec3(physicsSettings.gravity[0], physicsSettings.gravity[1], physicsSettings.gravity[2])
                : glm::vec3(0.0f);
            IPhysicsEngine& physics = PhysicsEngine::GetInstance().Get();
            if (physics.GetGravity() != desiredGravity) {
                physics.SetGravity(desiredGravity);
            }
        }
        PhysicsEngine::GetInstance().Get().Step(deltaTime);
        HierarchyManager::GetInstance().DispatchEvent<FixedUpdateTrigger>(deltaTime);
    }

    HierarchyManager::GetInstance().CommitDeferredDeletions();
}

void AnitoTracer_App::Render()
{
    EventSystem::DispatchTo(EVENT_RENDER_START, std::make_unique<EventArgs>());

    HierarchyManager& hierarchy = HierarchyManager::GetInstance();
    GUIManager& gui = GUIManager::GetInstance();

    // Everything the Render thread needs is copied into the frame: the scene moves on while it draws
    RenderFrame frame;
    frame.Settings = ProjectLoader::GetProjectSettings();
    frame.TAA = UserSettings::GetInstance().GetTAASettings();

    RenderData renderData;
    hierarchy.GetMainCameraMatrices(renderData.ViewMatrix, renderData.ProjectionMatrix);
    hierarchy.GatherRenderModels(renderData.Models, frame.Settings.materials);
    hierarchy.GatherLightData(renderData.Lights, frame.Settings.physical_lights);
    GatherParticleBatches(renderData.Particles);

    if (AppState::isReleaseBuild)
    {
        frame.Views.push_back({ RenderViewKind::Game, nullptr, std::move(renderData) });
    }
    else
    {
        // Views whose panel is closed, collapsed or behind another dock tab aren't rendered
        if (gui.IsEditorViewportShown()) {
            RenderData editorRenderData;
            hierarchy.GetEditorCameraMatrices(editorRenderData.ViewMatrix, editorRenderData.ProjectionMatrix);
            editorRenderData.Models = renderData.Models;
            editorRenderData.Lights = renderData.Lights;
            editorRenderData.Particles = renderData.Particles;

            if (frame.Settings.debug.show_physics_collider_wireframes) {
                editorRenderData.DebugLines = PhysicsEngine::GetInstance().Get().GetDebugLines();
            }

            hierarchy.GatherAudioZoneDebugLines(editorRenderData.DebugLines);

            hierarchy.GatherAudioReverbDebugLines(editorRenderData.DebugLines);

            HandleObjectPicking(editorRenderData);
            frame.Views.push_back({ RenderViewKind::Editor, m_pEditorTarget, std::move(editorRenderData) });
        }
        if (gui.IsGameViewportShown()) {
            frame.Views.insert(frame.Views.begin(), { RenderViewKind::Game, m_pGameTarget, std::move(renderData) });
        }
    }

    frame.DrawOver = gui.FinishFrame();
    frame.WaitUntilDrawn = gui.MustWaitUntilDrawn();
    RendererManager::GetInstance().SubmitFrame(std::move(frame));

    EventSystem::DispatchTo(EVENT_RENDER_END, std::make_unique<EventArgs>());
}

void AnitoTracer_App::HandleObjectPicking(const RenderData& renderData)
{
    auto& gui = GUIManager::GetInstance();

    // Only pick if we hover the Viewport image, click the left mouse, AND aren't clicking a Gizmo
    if (gui.IsEditorViewportHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver())
    {
        ImVec2 mousePos = ImGui::GetMousePos();
        ImVec2 viewPos = gui.GetEditorViewportPos();
        ImVec2 viewSize = gui.GetEditorViewportSize();

        // Convert absolute screen coordinates to viewport-local coordinates
        float localX = mousePos.x - viewPos.x;
        float localY = mousePos.y - viewPos.y;

        uint64_t pickedID = ObjectPicker::ProcessObjectPicking(renderData, localX, localY, viewSize.x, viewSize.y);

        if (pickedID != 0) {
            HierarchyObject* selectedObj = HierarchyObject::getById(pickedID);
            if (selectedObj) {
                std::cout << "Clicked on Model owned by: " << selectedObj->GetName() << std::endl;
                if (ImGui::GetIO().KeyCtrl) gui.ToggleSelectedObject(selectedObj);
                else gui.SetSelectedObject(selectedObj);
            }
        }
    }
}

void AnitoTracer_App::HandleInitializeEvent(const gbe::EventArgs*)
{
    std::cout << "Engine Initialized" << std::endl;
}

void AnitoTracer_App::HandleRenderStartEvent(const gbe::EventArgs *)
{
    //Avoid Spam- uncomment if necessary desu
    //std::cout << "Engine Render Start" << std::endl;
}

void AnitoTracer_App::HandleRenderEndEvent(const gbe::EventArgs *)
{
    //Avoid Spam- uncomment if necessary desu
    //std::cout << "Engine Render End" << std::endl;
}

void AnitoTracer_App::HandlePlay(const gbe::EventArgs *args)
{
    ProjectLoader::QuickSave(); // Do a quicksave first to not lose scene data.
    std::cout << "[App] HandlePlay: entering play mode" << std::endl;
    AppState::isPlaying = true;
    GUIManager::GetInstance().RequestGameViewportFocus();
}

void AnitoTracer_App::HandleStopPlay(const gbe::EventArgs *args)
{
    std::cout << "[App] HandleStopPlay: leaving play mode" << std::endl;
    AppState::isPlaying = false;

    // Reload the scene from disk to discard any changes made during play.
    std::filesystem::path scenePath = ProjectLoader::GetCurrentSceneFile();
    if (!scenePath.empty())
        ProjectLoader::LoadSceneFile(scenePath);
    else
        std::cerr << "You're supposed to have a scene before being able to play." << std::endl;

    AudioManager::GetInstance().ClearAudio();
}

void AnitoTracer_App::HandleThreadFailed(const ThreadEventArgs* args)
{
    std::cerr << "[Threading] Thread '" << args->threadName << "' failed: " << args->error << std::endl;
}

void AnitoTracer_App::HandleJobFailed(const JobEventArgs* args)
{
    std::cerr << "[Threading] Job '" << args->jobName << "' failed on " << args->threadName << ": " << args->error << std::endl;
}

void AnitoTracer_App::HandleAssetLoadFailed(const AssetLoadEventArgs* args)
{
    std::cerr << "[Assets] Loading " << args->assetType << " '" << args->assetName << "' failed: " << args->error << std::endl;
}

void AnitoTracer_App::HandleFileLoadFailed(const FileLoadEventArgs* args)
{
    std::cerr << "[Loading] " << (args->kind == LoadFileKind::Project ? "Project" : "Scene") << " '" << args->path
        << "' failed: " << args->error << std::endl;
}

void AnitoTracer_App::HandleWindowResizeEvent(const WindowResizeArgs* args)
{
    std::cout << "EVENT_ONWINDOWRESIZE: SwapChain resized to "
        << args->width << "x" << args->height << "!\n";

    RendererManager::GetInstance().OnResize(args->width, args->height);
}

void AnitoTracer_App::Shutdown()
{
    // Before anything is torn down: queued jobs finish and no other thread is left using the engine.
    // The loader first: what it has prepared but not committed is dropped, not made into GPU objects now.
    ProjectSceneLoadManager::GetInstance().Shutdown();
    AssetJobLoader::GetInstance().Shutdown();
    ThreadManager::GetInstance().Shutdown();

	HierarchyManager::GetInstance().Clear();

    if (m_pImmediateContext) m_pImmediateContext->Flush();
    if (m_pDevice) m_pDevice->IdleGPU();

    Diligent::ShaderManager::GetInstance().Shutdown();
    GUIManager::GetInstance().Shutdown();
    RendererManager::GetInstance().Shutdown(); // Shutdown the manager

    m_pSwapChain.Release();
    m_pImmediateContext.Release();
    m_pDevice.Release();
}