#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include <string>
#include <compare>
#include <filesystem>

#include <glm/vec3.hpp>

#include "Panels/BasePanel.hpp" 
#include "MenuBar.hpp"
#include "DockLayoutScaler.hpp"
#include "Gizmos/GizmoDrawer.hpp"

#include "Panels/HierarchyPanel.hpp"
#include "Panels/UserSettingsPanel.hpp"
#include "Panels/ProfilerPanel.hpp"
#include "Panels/FileExplorerPanel.hpp"
#include "Panels/ScriptEditorPanel.hpp"
#include "Panels/AnimationEditorPanel.hpp"
#include "Panels/FileOpeners/ScriptFileOpener.hpp"
#include "Panels/FileOpeners/AnimationFileOpener.hpp"
#include "Panels/InspectorPanel/InspectorPanel.hpp"

#include "Panels/InspectorPanel/Components/TransformUI.hpp"
#include "Panels/InspectorPanel/Components/CameraUI.hpp"
#include "Panels/InspectorPanel/Components/DirectionalLightUI.hpp"
#include "Panels/InspectorPanel/Components/PointLightUI.hpp"
#include "Panels/InspectorPanel/Components/SpotLightUI.hpp"
#include "Panels/InspectorPanel/Components/AreaLightUI.hpp"
#include "Panels/InspectorPanel/Components/ModelUI.hpp"
#include "Panels/InspectorPanel/Components/SubMeshUI.hpp"
#include "Panels/InspectorPanel/Components/AudioSourceUI.hpp"
#include "Panels/InspectorPanel/Components/ParticleSystemUI.hpp"
#include "Panels/InspectorPanel/Components/AnimationComponentUI.hpp"

#include "Panels/ViewportPanel/EditorPanel.hpp"
#include "Panels/ViewportPanel/GamePanel.hpp"
#include "Panels/InspectorPanel/Components/ColliderUI.hpp"

namespace Diligent {

    class UIRenderer;

    class GUIManager
    {
    public:
        static GUIManager& GetInstance();

        void Initialize(IRenderDevice* pDevice, const SwapChainDesc& SCDesc, NativeWindow nativeWindow);

        // The UI's part of a frame, in this order. Main calls them; each has the engine thread it names do the work and
        // waits for it, because panels and scripts use the scene itself (see UIRenderer).
        void NewFrame(Uint32 width, Uint32 height, SURFACE_TRANSFORM transform); // Main itself: the input is its own
        void DrawUI(bool& appRunning);                                           // UI: the editor's panels
        void DrawGameUI(float deltaTime);                                        // Game UI: scripts' "on GUI", while the game plays
        // UI, or Game UI in a build without the editor: ends the frame. Returns what draws it on the Render thread; empty
        // if no frame was begun
        std::function<void(IDeviceContext*)> FinishFrame();
        // True when the main thread has to wait until the finished frame is drawn, because drawing it changes ImGui's textures
        bool MustWaitUntilDrawn() const;

        void Shutdown();

        void InitializeDefaultPanels();
        void InitializeComponentDrawers();

        // Register a new panel to the manager
        void AddPanel(std::unique_ptr<BasePanel> panel)
        {
            m_Panels.push_back(std::move(panel));
        }

        BasePanel* GetPanel(const std::string& name);
        bool OpenPanel(const std::string& name);

        bool IsInitialized() const { return m_pImGuiRenderer != nullptr; }

        //Bridge function to set the selected object
        void SetSelectedObject(HierarchyObject::Ref obj);
        //Bridge for ctrl+click style add/remove from the selection
        void ToggleSelectedObject(HierarchyObject::Ref obj);
        //Bridge to get every selected object (top-level only, no selected ancestors)
        std::vector<HierarchyObject::Ref> GetSelectedRoots() const {
            return m_pHierarchyPanel ? m_pHierarchyPanel->GetSelectedRoots() : std::vector<HierarchyObject::Ref>{};
        }        //Bridge to get selected object
        HierarchyObject::Ref GetSelectedObject() const {
            return m_pHierarchyPanel ? m_pHierarchyPanel->GetSelectedObject() : nullptr;
        }

        GizmoDrawer& GetGizmoDrawer() { return m_GizmoDrawer; }
        void DrawGizmos(CameraComponent* pActiveCamera, float x, float y, float width, float height);

        void RegisterFileOpener(FileExplorerPanel::Opener opener);

        // Window layouts (ImGui .ini files stored in Assets/Default Layouts)
        static std::filesystem::path GetLayoutsDirectory() { return std::filesystem::path("Assets") / "Default Layouts"; }
        std::vector<std::string> GetAvailableLayouts() const;
        // Applied at the start of the next frame, never mid-frame
        void RequestLoadLayout(const std::string& name) { m_PendingLayout = name; }
        bool SaveCurrentLayout(const std::string& name);

        void RegisterViewportPanels(std::function<ITextureView* ()> gameSrvGetter, std::function<ITextureView* ()> editorSrvGetter);

        // Whether each viewport is on screen this frame (not closed, collapsed or behind another dock tab)
        bool IsEditorViewportShown() const { return m_pEditorPanel && m_pEditorPanel->IsViewportShown(); }
        bool IsGameViewportShown() const { return m_pGamePanel && m_pGamePanel->IsViewportShown(); }

        void SetEditorViewportInfo(ImVec2 pos, ImVec2 size, bool hovered, bool focused) {
            m_EditorViewportPos = pos;
            m_EditorViewportSize = size;
            m_IsEditorViewportHovered = hovered;
            m_IsEditorViewportFocused = focused;
        }

        ImVec2 GetEditorViewportPos() const { return m_EditorViewportPos; }
        ImVec2 GetEditorViewportSize() const { return m_EditorViewportSize; }
        bool IsEditorViewportHovered() const { return m_IsEditorViewportHovered; }
        bool IsEditorViewportFocused() const { return m_IsEditorViewportFocused; }

        void SetGameViewportInfo(ImVec2 pos, ImVec2 size, bool hovered, bool focused) {
            m_GameViewportPos = pos;
            m_GameViewportSize = size;
            m_IsGameViewportHovered = hovered;
            m_IsGameViewportFocused = focused;
        }

        ImVec2 GetGameViewportPos() const { return m_GameViewportPos; }
        ImVec2 GetGameViewportSize() const { return m_GameViewportSize; }
        bool IsGameViewportHovered() const { return m_IsGameViewportHovered; }
        bool IsGameViewportFocused() const { return m_IsGameViewportFocused; }

        glm::vec3 ScriptWorldToScreen(const glm::vec3& world) const;
        void ScriptFillRect(const glm::vec3& min, const glm::vec3& max, const glm::vec3& rgb, float alpha) const;
        void ScriptDrawRect(const glm::vec3& min, const glm::vec3& max, const glm::vec3& rgb, float alpha,
                            float thickness) const;

        // Brings the Game panel to the front and gives it input focus (e.g. when Play starts).
        void RequestGameViewportFocus();

    private:
        GUIManager() = default;
        ~GUIManager();

        GUIManager(const GUIManager&) = delete;
        GUIManager& operator=(const GUIManager&) = delete;

        std::unique_ptr<UIRenderer> m_pImGuiRenderer;

        //Cache ref for laters
        HierarchyPanel* m_pHierarchyPanel = nullptr;
        FileExplorerPanel* m_pFileExplorerPanel = nullptr;
        ScriptEditorPanel* m_pScriptEditorPanel = nullptr;
        AnimationEditorPanel* m_pAnimationEditorPanel = nullptr;
        GamePanel* m_pGamePanel = nullptr;
        EditorPanel* m_pEditorPanel = nullptr;
        std::vector<FileExplorerPanel::Opener> m_FileOpeners;

        // Manage all UI windows dynamically
        std::vector<std::unique_ptr<BasePanel>> m_Panels;

        // Hold a reference to the engine's device
        RefCntAutoPtr<IRenderDevice> m_pDevice;

        // The dedicated menu bar instance
        MenuBar m_MenuBar;

        std::string m_PendingLayout;
        DockLayoutScaler m_DockLayoutScaler;

        //Gizmo Drawer instance
        GizmoDrawer m_GizmoDrawer;

        ImVec2 m_EditorViewportPos = { 0, 0 };
        ImVec2 m_EditorViewportSize = { 0, 0 };
        bool m_IsEditorViewportHovered = false;
        bool m_IsEditorViewportFocused = false;
        ImVec2 m_GameViewportPos = { 0, 0 };
        ImVec2 m_GameViewportSize = { 0, 0 };
        bool m_IsGameViewportHovered = false;
        bool m_IsGameViewportFocused = false;
        bool m_FrameStarted = false;

        // EVENT_UI_DRAWN and EVENT_GAME_UI_DRAWN: the frame that is being built, and the time each thread spent on it so far
        std::uint64_t m_FrameNumber = 0;
        double m_PanelSeconds = 0.0;
        double m_GameUISeconds = 0.0;
        bool m_HasGameUI = false; // DrawGameUI was called for this frame

        void DrawPanels(bool& appRunning);
        void GetScriptViewport(ImVec2& pos, ImVec2& size) const;
    };

}