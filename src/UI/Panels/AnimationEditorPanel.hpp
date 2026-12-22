#pragma once

#include "BasePanel.hpp"
#include "AnimationEditor/AnimationEditorDocument.hpp"
#include "HierarchyObject.hpp"
#include "GUID.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace Diligent {
    class AnimationEditorPanel final : public BasePanel {
    public:
        explicit AnimationEditorPanel(const std::string& name = "Animation Editor");
        bool OpenFile(const std::filesystem::path& path);
        void Draw() override;

    private:
        struct TransformSnapshot {
            HierarchyObject::Ref object;
            glm::vec3 position;
            glm::vec3 rotation;
            glm::vec3 scale;
        };

        struct SelectedKey {
            std::size_t track = 0;
            int group = 0;
            int channel = 0;
            std::size_t key = 0;
            bool hasSelection = false;
            bool valid = false;
        };

        void DrawToolbar();
        void DrawDopesheet();
        void DrawKeyInspector();
        void DrawTargetBinding();
        void DrawCloseConfirmation();
        void PreviewAt(float time);
        void CapturePreviewState();
        void RestorePreviewState();
        void RecordCurrentTransform();
        bool RecordTransform(Transform* transform);
        void ToggleRecordMode();
        void SetPlayhead(float time);
        void DrawTransformControls();
        void AddTrackForSelectedObject();
        void UpdateTargetLink();
        void LinkTarget(HierarchyObject::Ref target, const std::string& reason);
        void MarkTargetUnavailable(const std::string& reason);
        void BeginOpen(const std::filesystem::path& path);
        void FinishOpen(const std::filesystem::path& path);
        bool Save();
        AnimationKeyframe* GetSelectedKey();
        AnimationCurve* GetCurve(std::size_t track, int group, int channel);
        static const char* GroupName(int group);
        static const char* ChannelName(int channel);

        std::unique_ptr<AnimationEditor::EditorDocument> m_document;
        std::filesystem::path m_pendingPath;
        HierarchyObject::Ref m_target;
        HierarchyObject::Ref m_lastAnimationTarget;
        gbe::GUID m_targetGuid = gbe::GUID::Empty();
        gbe::GUID m_lastAnimationTargetGuid = gbe::GUID::Empty();
        std::vector<TransformSnapshot> m_previewSnapshots;
        SelectedKey m_selected;
        SelectedKey m_draggedKey;
        float m_playhead = 0.0f;
        double m_recordFeedbackUntil = 0.0;
        bool m_playing = false;
        bool m_scrubbing = false;
        bool m_recordMode = false;
        bool m_previewActive = false;
        bool m_targetAvailable = false;
        bool m_followAnimationSelection = true;
        float m_timelineZoom = 1.0f;
        bool m_openConfirmation = false;
        bool m_closeRequested = false;
        std::string m_status;
        std::string m_targetStatus;
    };
}
