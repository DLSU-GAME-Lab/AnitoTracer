#include "AnimationEditorPanel.hpp"

#include "Components/Animation/AnimationComponent.hpp"
#include "Components/Transform.hpp"
#include "FileOpeners/FileOpener.hpp"
#include "GUIManager.hpp"
#include "AnimationEditor/AnimationRecordingContext.hpp"
#include "../../AppState.hpp"
#include "SceneRegistry.hpp"
#include "AssetDatabase.hpp"

#include <imgui.h>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace {
    constexpr float TrackRowHeight = 22.0f;
    constexpr float LabelWidth = 190.0f;

    void SortKeys(AnimationCurve& curve) {
        std::stable_sort(curve.keys.begin(), curve.keys.end(),
            [](const AnimationKeyframe& left, const AnimationKeyframe& right) {
                return left.time < right.time;
            });
    }

}

namespace Diligent {
    AnimationEditorPanel::AnimationEditorPanel(const std::string& name) : BasePanel(name) {
        AnimationEditor::RecordingContext::SetChangeHandler(
            [this](Transform* transform) {
                if (m_recordMode && m_IsVisible) RecordTransform(transform);
            });
    }

    bool AnimationEditorPanel::OpenFile(const std::filesystem::path& path) {
        const auto normalized = FileOpeners::NormalizePath(path);
        BeginOpen(normalized);
        return !m_pendingPath.empty() || (m_document && m_document->GetPath() == normalized);
    }

    void AnimationEditorPanel::BeginOpen(const std::filesystem::path& path) {
        if (m_document && m_document->GetPath() == path) {
            Open();
            return;
        }
        if (m_document && m_document->IsDirty() &&
            m_document->GetPath() != path) {
            m_pendingPath = path;
            m_openConfirmation = true;
            Open();
            return;
        }
        FinishOpen(path);
    }

    void AnimationEditorPanel::FinishOpen(const std::filesystem::path& path) {
        m_playing = false;
        RestorePreviewState();
        auto document = std::make_unique<AnimationEditor::EditorDocument>();
        if (!document->Load(path)) {
            m_status = "Failed to open " + path.filename().string();
            Open();
            return;
        }

        m_document = std::move(document);
        m_target = {};
        m_targetGuid = gbe::GUID::Empty();
        m_targetAvailable = false;
        LinkTarget(GUIManager::GetInstance().GetSelectedObject(), "clip opened");
        m_playhead = 0.0f;
        m_playing = false;
        m_recordMode = false;
        m_selected = {};
        m_status.clear();
        Open();
    }

    bool AnimationEditorPanel::Save() {
        if (!m_document || m_document->Save()) {
            m_status.clear();
            return true;
        }
        m_status = "Failed to save animation clip";
        return false;
    }

    void AnimationEditorPanel::Draw() {
        if (!m_IsVisible) return;
        if (ImGui::Begin(m_Name.c_str(), &m_IsVisible)) {
            if (!m_document) {
                ImGui::TextDisabled("Open a .anim file from the File Explorer.");
            } else {
                UpdateTargetLink();
                DrawToolbar();
                DrawDopesheet();
                DrawKeyInspector();
                if (!m_status.empty()) ImGui::TextDisabled("%s", m_status.c_str());
            }
            DrawCloseConfirmation();
        }
        if (!m_IsVisible) {
            if (m_document && m_document->IsDirty()) {
                m_IsVisible = true;
                m_closeRequested = true;
            } else {
                m_playing = false;
                RestorePreviewState();
            }
        }
        ImGui::End();
    }

    void AnimationEditorPanel::DrawToolbar() {
        AnimationClipData& clip = m_document->GetClip();
        if (AppState::isPlaying && (m_playing || m_previewActive || m_recordMode)) {
            m_playing = false;
            m_recordMode = false;
            RestorePreviewState();
            m_status = "Editor preview stopped because engine Play mode started.";
        }
        DrawTargetBinding();

        if (ImGui::Button("Save")) Save();
        ImGui::SameLine();
        if (ImGui::Button("Add Track")) AddTrackForSelectedObject();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, m_recordMode
            ? ImVec4(0.75f, 0.08f, 0.08f, 1.0f)
            : ImGui::GetStyleColorVec4(ImGuiCol_Button));
        if (ImGui::Button(m_recordMode ? "Recording  [ON]" : "Record  [OFF]"))
            ToggleRecordMode();
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Transform edits automatically create keys at the playhead.");
        ImGui::SameLine();
        const bool canKey = m_targetAvailable && GUIManager::GetInstance().GetSelectedObject();
        ImGui::BeginDisabled(!canKey);
        if (ImGui::Button("Key Current")) RecordCurrentTransform();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(AppState::isPlaying || !m_targetAvailable);
        if (ImGui::Button("Preview Play")) {
            m_playing = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Pause")) m_playing = false;
        ImGui::SameLine();
        if (ImGui::Button("Stop")) {
            m_playing = false;
            m_playhead = 0.0f;
            PreviewAt(m_playhead);
        }
        ImGui::SameLine();
        if (ImGui::Button("Exit Preview")) {
            m_playing = false;
            RestorePreviewState();
        }
        ImGui::EndDisabled();
        if (AppState::isPlaying && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("AnimationComponent playback owns the scene while the engine is in Play mode.");
        }

        if (ImGui::GetTime() < m_recordFeedbackUntil) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.3f, 0.95f, 0.45f, 1.0f), "Keyframe recorded");
        }

        ImGui::Separator();
        char name[128] = {};
        std::copy_n(clip.name.c_str(), std::min(clip.name.size(), sizeof(name) - 1), name);
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::InputText("Name", name, sizeof(name))) {
            clip.name = name;
            m_document->MarkDirty();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f);
        if (ImGui::InputFloat("FPS", &clip.framesPerSecond, 0.0f, 0.0f, "%.1f") &&
            clip.framesPerSecond > 0.0f) {
            m_document->MarkDirty();
        }
        if (clip.framesPerSecond <= 0.0f) clip.framesPerSecond = 1.0f;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f);
        if (ImGui::InputFloat("Duration", &clip.duration, 0.0f, 0.0f, "%.3f")) {
            clip.duration = std::max(0.0f, clip.duration);
            m_playhead = std::min(m_playhead, clip.duration);
            m_document->MarkDirty();
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Loop", &clip.loop)) m_document->MarkDirty();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f);
        float playhead = m_playhead;
        if (ImGui::SliderFloat("Time", &playhead, 0.0f, std::max(0.001f, clip.duration), "%.3fs"))
            SetPlayhead(playhead);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.0f);
        ImGui::SliderFloat("Zoom", &m_timelineZoom, 0.5f, 4.0f, "%.1fx");

        if (m_recordMode && !m_targetAvailable) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f),
                "Record mode is suspended because the animation target is unavailable.");
        }

        if (m_playing && clip.duration > 0.0f) {
            m_playhead += ImGui::GetIO().DeltaTime;
            if (m_playhead > clip.duration) {
                if (clip.loop) m_playhead = std::fmod(m_playhead, clip.duration);
                else {
                    m_playhead = clip.duration;
                    m_playing = false;
                }
            }
            PreviewAt(m_playhead);
        }
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
            !ImGui::GetIO().WantTextInput &&
            ImGui::IsKeyPressed(ImGuiKey_K)) {
            if (m_recordMode) RecordCurrentTransform();
            else {
                ToggleRecordMode();
            }
        }
        DrawTransformControls();
    }

    void AnimationEditorPanel::DrawDopesheet() {
        AnimationClipData& clip = m_document->GetClip();
        const float duration = std::max(clip.duration, 0.001f);
        if (!ImGui::BeginChild("##animation_dopesheet", ImVec2(0, -90.0f), true,
            ImGuiWindowFlags_HorizontalScrollbar)) {
            ImGui::EndChild();
            return;
        }

        const ImVec2 timelineStart = ImGui::GetCursorScreenPos();
        const float visibleTimelineWidth =
            std::max(120.0f, ImGui::GetContentRegionAvail().x - LabelWidth);
        const float framePixels = 12.0f * std::clamp(m_timelineZoom, 0.5f, 4.0f);
        const float timelineWidth = std::max(visibleTimelineWidth,
            duration * std::max(1.0f, clip.framesPerSecond) * framePixels);
        ImGui::Dummy(ImVec2(LabelWidth, 22.0f));
        ImGui::SameLine();
        ImGui::BeginDisabled(false);
        ImGui::InvisibleButton("##ruler", ImVec2(timelineWidth, 22.0f),
            ImGuiButtonFlags_MouseButtonLeft);
        const ImVec2 rulerMin = ImGui::GetItemRectMin();
        const ImVec2 rulerMax = ImGui::GetItemRectMax();
        const float timelineX = rulerMin.x;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            m_scrubbing = true;
        }
        if (m_scrubbing && ImGui::IsItemActive()) {
            const float relative = std::clamp((ImGui::GetIO().MousePos.x - timelineX) / timelineWidth, 0.0f, 1.0f);
            SetPlayhead(relative * duration);
        }
        if (ImGui::IsItemDeactivated()) m_scrubbing = false;
        ImGui::EndDisabled();
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(ImVec2(timelineX, timelineStart.y), rulerMax,
            m_recordMode ? IM_COL32(100, 30, 30, 255) : IM_COL32(38, 38, 42, 255));
        const int frameLines = std::max(1, static_cast<int>(duration * clip.framesPerSecond));
        for (int frame = 0; frame <= frameLines; ++frame) {
            const float x = timelineX + timelineWidth * (static_cast<float>(frame) / frameLines);
            drawList->AddLine(ImVec2(x, timelineStart.y), ImVec2(x, timelineStart.y + 6.0f),
                IM_COL32(130, 130, 140, 255));
        }

        for (std::size_t trackIndex = 0; trackIndex < clip.tracks.size(); ++trackIndex) {
            const AnimationTrack& track = clip.tracks[trackIndex];
            ImGui::PushID(static_cast<int>(trackIndex));
            ImGui::TextUnformatted(track.relativePath.empty() ? "." : track.relativePath.c_str());
            ImGui::Separator();
            for (int group = 0; group < 3; ++group) {
                for (int channel = 0; channel < 3; ++channel) {
                    ImGui::PushID(group * 3 + channel);
                    ImGui::Text("  %s.%s", GroupName(group), ChannelName(channel));
                    ImGui::SameLine(LabelWidth);
                    ImGui::InvisibleButton("##track_row", ImVec2(timelineWidth, TrackRowHeight));
                    const ImVec2 itemMin = ImGui::GetItemRectMin();
                    const ImVec2 itemMax = ImGui::GetItemRectMax();
                    drawList->AddRectFilled(itemMin, itemMax,
                        (trackIndex % 2 == 0) ? IM_COL32(31, 31, 35, 255) : IM_COL32(34, 34, 39, 255));
                    AnimationCurve* curve = GetCurve(trackIndex, group, channel);
                    if (!curve) {
                        ImGui::PopID();
                        continue;
                    }
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                        bool hitKey = false;
                        for (std::size_t keyIndex = 0; keyIndex < curve->keys.size(); ++keyIndex) {
                            const float keyX = timelineX +
                                timelineWidth * std::clamp(curve->keys[keyIndex].time / duration, 0.0f, 1.0f);
                            if (std::abs(ImGui::GetIO().MousePos.x - keyX) <= 8.0f) {
                                m_selected = { trackIndex, group, channel, keyIndex, true, true };
                                m_draggedKey = m_selected;
                                hitKey = true;
                                break;
                            }
                        }
                        if (!hitKey) {
                            m_scrubbing = true;
                            SetPlayhead(std::clamp(
                                (ImGui::GetIO().MousePos.x - timelineX) / timelineWidth,
                                0.0f, 1.0f) * duration);
                            m_selected = { trackIndex, group, channel, 0, true, false };
                            m_draggedKey = {};
                        }
                    }
                    if (m_scrubbing && ImGui::IsItemActive() && !m_draggedKey.valid) {
                        SetPlayhead(std::clamp(
                            (ImGui::GetIO().MousePos.x - timelineX) / timelineWidth,
                            0.0f, 1.0f) * duration);
                    }
                    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
                        m_draggedKey.valid && m_draggedKey.track == trackIndex &&
                        m_draggedKey.group == group && m_draggedKey.channel == channel &&
                        m_draggedKey.key < curve->keys.size()) {
                        const float frame = 1.0f / std::max(1.0f, clip.framesPerSecond);
                        AnimationKeyframe& key = curve->keys[m_draggedKey.key];
                        key.time = std::round(std::clamp(
                            (ImGui::GetIO().MousePos.x - timelineX) / timelineWidth, 0.0f, 1.0f) *
                            clip.duration / frame) * frame;
                        m_playhead = key.time;
                        m_document->MarkDirty();
                        PreviewAt(m_playhead);
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit() && m_draggedKey.valid) {
                        if (m_draggedKey.key < curve->keys.size()) {
                            const AnimationKeyframe moved = curve->keys[m_draggedKey.key];
                            SortKeys(*curve);
                            const auto movedKey = std::find_if(curve->keys.begin(), curve->keys.end(),
                                [&](const AnimationKeyframe& candidate) {
                                    return std::abs(candidate.time - moved.time) < 0.0001f &&
                                        std::abs(candidate.value - moved.value) < 0.0001f &&
                                        candidate.interpolation == moved.interpolation;
                                });
                            if (movedKey != curve->keys.end()) {
                                m_selected.key =
                                    static_cast<std::size_t>(movedKey - curve->keys.begin());
                            }
                        }
                        m_draggedKey = {};
                    }
                    if (ImGui::IsItemDeactivated()) m_scrubbing = false;

                    for (std::size_t keyIndex = 0; keyIndex < curve->keys.size(); ++keyIndex) {
                        const AnimationKeyframe& key = curve->keys[keyIndex];
                        const float x = timelineX + timelineWidth *
                            std::clamp(key.time / duration, 0.0f, 1.0f);
                        const float y = itemMin.y + (itemMax.y - itemMin.y) * 0.5f;
                        const ImVec2 points[] = {
                            {x, y - 5.0f}, {x + 5.0f, y}, {x, y + 5.0f}, {x - 5.0f, y}
                        };
                        const bool isSelected = m_selected.valid && m_selected.track == trackIndex &&
                            m_selected.group == group && m_selected.channel == channel &&
                            m_selected.key == keyIndex;
                        const bool justRecorded = ImGui::GetTime() < m_recordFeedbackUntil;
                        drawList->AddConvexPolyFilled(points, 4,
                            isSelected
                                ? (justRecorded ? IM_COL32(70, 255, 110, 255)
                                                : IM_COL32(255, 208, 80, 255))
                                : IM_COL32(90, 180, 255, 255));
                    }
                    ImGui::PopID();
                }
            }
            ImGui::PopID();
        }

        const float playheadX = timelineX + timelineWidth * std::clamp(m_playhead / duration, 0.0f, 1.0f);
        drawList->AddLine(ImVec2(playheadX, timelineStart.y),
            ImVec2(playheadX, ImGui::GetCursorScreenPos().y), IM_COL32(255, 90, 90, 220), 2.0f);
        if (m_playing || m_scrubbing) {
            const ImVec2 windowPos = ImGui::GetWindowPos();
            const ImVec2 windowSize = ImGui::GetWindowSize();
            const float visibleLeft = windowPos.x + 12.0f;
            const float visibleRight = windowPos.x + windowSize.x - 12.0f;
            const float edgeSpeed = m_scrubbing ? 18.0f : 8.0f;
            const float guideX = m_scrubbing ? ImGui::GetIO().MousePos.x : playheadX;
            if (guideX < visibleLeft || (m_scrubbing && guideX < visibleLeft + 24.0f))
                ImGui::SetScrollX(std::max(0.0f, ImGui::GetScrollX() -
                    std::min(edgeSpeed, visibleLeft + 24.0f - guideX)));
            else if (guideX > visibleRight || (m_scrubbing && guideX > visibleRight - 24.0f))
                ImGui::SetScrollX(ImGui::GetScrollX() +
                    std::min(edgeSpeed, guideX - visibleRight + 24.0f));
        }
        ImGui::EndChild();
    }

    void AnimationEditorPanel::DrawKeyInspector() {
        AnimationKeyframe* key = GetSelectedKey();
        if (!key) {
            if (m_selected.hasSelection &&
                m_selected.track < m_document->GetClip().tracks.size() &&
                ImGui::Button("Delete Track")) {
                m_document->GetClip().tracks.erase(
                    m_document->GetClip().tracks.begin() + m_selected.track);
                m_selected = {};
                m_document->MarkDirty();
            }
            ImGui::TextDisabled("Select a keyframe to edit it.");
            return;
        }

        bool changed = ImGui::InputFloat("Time", &key->time, 1.0f / std::max(
            1.0f, m_document->GetClip().framesPerSecond), 0.0f);
        changed |= ImGui::InputFloat("Value", &key->value);
        int interpolation = static_cast<int>(key->interpolation);
        const char* items[] = { "Linear", "Step" };
        if (ImGui::Combo("Interpolation", &interpolation, items, IM_ARRAYSIZE(items))) {
            key->interpolation = static_cast<AnimationInterpolation>(interpolation);
            changed = true;
        }
        if (ImGui::Button("Delete Key")) {
            if (AnimationCurve* curve = GetCurve(m_selected.track, m_selected.group, m_selected.channel)) {
                if (m_selected.key < curve->keys.size()) curve->keys.erase(curve->keys.begin() + m_selected.key);
            }
            m_selected = {};
            m_document->MarkDirty();
            PreviewAt(m_playhead);
            return;
        }
        if (changed) {
            key->time = std::clamp(key->time, 0.0f, m_document->GetClip().duration);
            const AnimationKeyframe changedKey = *key;
            if (AnimationCurve* curve = GetCurve(m_selected.track, m_selected.group, m_selected.channel)) {
                SortKeys(*curve);
                const auto movedKey = std::find_if(curve->keys.begin(), curve->keys.end(),
                    [&](const AnimationKeyframe& candidate) {
                        return std::abs(candidate.time - changedKey.time) < 0.0001f &&
                            std::abs(candidate.value - changedKey.value) < 0.0001f &&
                            candidate.interpolation == changedKey.interpolation;
                    });
                if (movedKey != curve->keys.end()) {
                    m_selected.key = static_cast<std::size_t>(movedKey - curve->keys.begin());
                }
            }
            m_document->MarkDirty();
            PreviewAt(m_playhead);
        }
    }

    void AnimationEditorPanel::DrawCloseConfirmation() {
        if (!m_openConfirmation && !m_closeRequested) return;
        ImGui::OpenPopup("Unsaved Animation Clip");
        if (!ImGui::BeginPopupModal("Unsaved Animation Clip", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        ImGui::TextUnformatted("Save changes before switching clips?");
        if (ImGui::Button("Save")) {
            if (Save()) {
                if (m_openConfirmation) FinishOpen(m_pendingPath);
                else {
                    m_playing = false;
                    RestorePreviewState();
                    m_document.reset();
                    m_IsVisible = false;
                }
                m_openConfirmation = m_closeRequested = false;
                m_pendingPath.clear();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard")) {
            if (m_openConfirmation) FinishOpen(m_pendingPath);
            else {
                m_playing = false;
                RestorePreviewState();
                m_document.reset();
                m_IsVisible = false;
            }
            m_openConfirmation = m_closeRequested = false;
            m_pendingPath.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            m_openConfirmation = m_closeRequested = false;
            m_pendingPath.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    AnimationCurve* AnimationEditorPanel::GetCurve(std::size_t trackIndex, int group, int channel) {
        if (!m_document || trackIndex >= m_document->GetClip().tracks.size() || channel < 0 || channel > 2)
            return nullptr;
        AnimationTrack& track = m_document->GetClip().tracks[trackIndex];
        if (group == 0) return &track.position[channel];
        if (group == 1) return &track.rotation[channel];
        if (group == 2) return &track.scale[channel];
        return nullptr;
    }

    AnimationKeyframe* AnimationEditorPanel::GetSelectedKey() {
        AnimationCurve* curve = GetCurve(m_selected.track, m_selected.group, m_selected.channel);
        if (!m_selected.hasSelection || !m_selected.valid || !curve ||
            m_selected.key >= curve->keys.size()) return nullptr;
        return &curve->keys[m_selected.key];
    }

    const char* AnimationEditorPanel::GroupName(int group) {
        static const char* names[] = { "Position", "Rotation", "Scale" };
        return group >= 0 && group < 3 ? names[group] : "";
    }

    const char* AnimationEditorPanel::ChannelName(int channel) {
        static const char* names[] = { "X", "Y", "Z" };
        return channel >= 0 && channel < 3 ? names[channel] : "";
    }

    void AnimationEditorPanel::DrawTargetBinding() {
        HierarchyObject::Ref selected = GUIManager::GetInstance().GetSelectedObject();
        AnimationComponent* selectedAnimation =
            selected.GetPtr() ? selected.GetPtr()->GetComponent<AnimationComponent>() : nullptr;
        HierarchyObject* target = m_target.GetPtr();
        AnimationComponent* targetAnimation =
            target ? target->GetComponent<AnimationComponent>() : nullptr;
        const ImVec4 linkColor = m_targetAvailable
            ? ImVec4(0.35f, 0.90f, 0.45f, 1.0f)
            : ImVec4(1.0f, 0.35f, 0.25f, 1.0f);

        ImGui::TextColored(linkColor, "Animation Target: %s",
            m_targetAvailable && target ? target->GetName().c_str() : "UNLINKED");
        ImGui::SameLine();
        const char* previewState = "inactive";
        if (AppState::isPlaying) previewState = "runtime (AnimationComponent)";
        else if (m_playing) previewState = "editor playing";
        else if (m_previewActive) previewState = "editor previewing";
        ImGui::TextDisabled("| Preview: %s", previewState);
        ImGui::TextDisabled("%s", m_targetStatus.c_str());
        if (targetAnimation) {
            const std::string componentClip = targetAnimation->GetClip();
            ImGui::TextDisabled("Component clip: %s",
                componentClip.empty() ? "(none)" : componentClip.c_str());
            auto* openAsset = gbe::AssetDatabase::GetAssetByPath(m_document->GetPath());
            auto* openClip = dynamic_cast<AnimationClip*>(openAsset);
            if (openClip) {
                const bool matches =
                    targetAnimation->GetAnimationClip().GetGUID() == openClip->GetGUID();
                ImGui::SameLine();
                ImGui::TextColored(matches
                        ? ImVec4(0.35f, 0.90f, 0.45f, 1.0f)
                        : ImVec4(1.0f, 0.75f, 0.2f, 1.0f),
                    matches ? "| open clip assigned" : "| different clip assigned");
                if (!matches) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Use Open Clip")) {
                        targetAnimation->SetAnimationClip(
                            gbe::AssetRef<AnimationClip>(openClip));
                        m_status = "Assigned the open clip to the linked AnimationComponent.";
                    }
                }
            }
        }

        ImGui::Checkbox("Follow animation-component selection", &m_followAnimationSelection);
        ImGui::SameLine();
        ImGui::BeginDisabled(!selectedAnimation);
        if (ImGui::Button("Link Selection"))
            LinkTarget(selected, "linked from hierarchy selection");
        ImGui::EndDisabled();
        ImGui::SameLine();

        HierarchyObject::Ref lastTarget = m_lastAnimationTarget;
        if (!lastTarget && m_lastAnimationTargetGuid != gbe::GUID::Empty())
            lastTarget = gbe::SceneRegistry::GetInstance().Resolve<HierarchyObject>(
                m_lastAnimationTargetGuid);
        ImGui::BeginDisabled(!lastTarget ||
            !lastTarget.GetPtr()->GetComponent<AnimationComponent>());
        if (ImGui::Button("Relink Last Animator"))
            LinkTarget(lastTarget, "relinked last selected animation component");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_targetAvailable);
        if (ImGui::Button("Unlink")) {
            m_followAnimationSelection = false;
            m_playing = false;
            m_recordMode = false;
            RestorePreviewState();
            m_target = {};
            m_targetGuid = gbe::GUID::Empty();
            MarkTargetUnavailable("Target was manually unlinked.");
        }
        ImGui::EndDisabled();
        ImGui::Separator();
    }

    void AnimationEditorPanel::LinkTarget(
        HierarchyObject::Ref target, const std::string& reason) {
        HierarchyObject* object = target.GetPtr();
        if (!object) {
            MarkTargetUnavailable("The requested target no longer exists.");
            return;
        }
        if (!object->GetComponent<AnimationComponent>()) {
            MarkTargetUnavailable(
                "Target '" + object->GetName() + "' has no AnimationComponent.");
            return;
        }

        if (m_target != target) {
            m_playing = false;
            m_recordMode = false;
            RestorePreviewState();
            m_target = target;
        }
        m_targetGuid = object->GetGUID();
        m_lastAnimationTarget = target;
        m_lastAnimationTargetGuid = m_targetGuid;
        m_targetAvailable = true;
        m_targetStatus = "Linked: " + reason + ".";
        m_status.clear();
    }

    void AnimationEditorPanel::MarkTargetUnavailable(const std::string& reason) {
        const bool changed = m_targetAvailable || m_targetStatus != reason;
        m_playing = false;
        m_recordMode = false;
        if (m_target)
            RestorePreviewState();
        else {
            m_previewSnapshots.clear();
            m_previewActive = false;
        }
        m_targetAvailable = false;
        m_targetStatus = reason;
        if (changed) m_status = "Animation target unavailable: " + reason;
    }

    void AnimationEditorPanel::UpdateTargetLink() {
        HierarchyObject::Ref selected = GUIManager::GetInstance().GetSelectedObject();
        if (selected.GetPtr() && selected.GetPtr()->GetComponent<AnimationComponent>()) {
            m_lastAnimationTarget = selected;
            m_lastAnimationTargetGuid = selected.GetPtr()->GetGUID();
            if (m_followAnimationSelection && m_target != selected) {
                LinkTarget(selected, "followed the last selected AnimationComponent");
                return;
            }
        }

        if (HierarchyObject* target = m_target.GetPtr()) {
            if (target->GetComponent<AnimationComponent>()) {
                m_targetAvailable = true;
                m_targetGuid = target->GetGUID();
                if (m_targetStatus.empty() ||
                    m_targetStatus.rfind("Target '", 0) == 0 ||
                    m_targetStatus.find("no longer") != std::string::npos) {
                    m_targetStatus = "Linked to '" + target->GetName() + "'.";
                }
                return;
            }
            MarkTargetUnavailable(
                "Target '" + target->GetName() + "' has no AnimationComponent.");
            return;
        }

        if (m_targetGuid != gbe::GUID::Empty()) {
            HierarchyObject::Ref restored =
                gbe::SceneRegistry::GetInstance().Resolve<HierarchyObject>(m_targetGuid);
            if (restored.GetPtr() && restored.GetPtr()->GetComponent<AnimationComponent>()) {
                LinkTarget(restored, "restored after scene or hierarchy rebuild");
                return;
            }
        }

        if (m_followAnimationSelection && m_lastAnimationTargetGuid != gbe::GUID::Empty()) {
            HierarchyObject::Ref last =
                gbe::SceneRegistry::GetInstance().Resolve<HierarchyObject>(
                    m_lastAnimationTargetGuid);
            if (last.GetPtr() && last.GetPtr()->GetComponent<AnimationComponent>()) {
                LinkTarget(last, "reused the last selected AnimationComponent");
                return;
            }
        }

        MarkTargetUnavailable(m_targetGuid != gbe::GUID::Empty()
            ? "Linked object was deleted or is not currently loaded."
            : "Select an object with an AnimationComponent to link this clip.");
    }

    void AnimationEditorPanel::CapturePreviewState() {
        if (m_previewActive || !m_target) return;
        const auto capture = [this](auto&& self, HierarchyObject::Ref object) -> void {
            if (!object) return;
            if (Transform* transform = object.GetPtr()->GetTransform()) {
                m_previewSnapshots.push_back({
                    object,
                    transform->GetLocalPosition(),
                    transform->GetEulerAnglesDegrees(),
                    transform->GetLocalScale()
                });
            }
            for (const auto& child : object.GetPtr()->GetChildren()) self(self, child.get());
        };
        capture(capture, m_target);
        m_previewActive = true;
    }

    void AnimationEditorPanel::RestorePreviewState() {
        if (!m_previewActive) return;
        for (const TransformSnapshot& snapshot : m_previewSnapshots) {
            if (Transform* transform = snapshot.object.GetPtr() ? snapshot.object.GetPtr()->GetTransform() : nullptr) {
                transform->SetPosition(snapshot.position);
                transform->SetEulerAnglesDegrees(snapshot.rotation);
                transform->SetScale(snapshot.scale);
                transform->SyncPhysics();
            }
        }
        m_previewSnapshots.clear();
        m_previewActive = false;
    }

    void AnimationEditorPanel::PreviewAt(float time) {
        if (!m_document || !m_targetAvailable || !m_target) {
            const std::string reason = m_targetStatus.empty()
                ? "No animation target is linked."
                : m_targetStatus;
            MarkTargetUnavailable(reason);
            return;
        }
        CapturePreviewState();
        RestorePreviewState();
        CapturePreviewState();
        AnimationComponent::EvaluateClip(m_document->GetClip(), time, m_target);
    }

    void AnimationEditorPanel::AddTrackForSelectedObject() {
        if (!m_document) return;
        HierarchyObject::Ref selected = GUIManager::GetInstance().GetSelectedObject();
        if (!selected || !m_targetAvailable || !m_target) {
            m_status = "Select an object below the animation target first.";
            return;
        }
        const std::string relativePath = AnimationComponent::GetRelativePath(m_target, selected);
        if (relativePath.empty()) {
            m_status = "Selected object is not below the current animation target.";
            return;
        }
        AnimationClipData& clip = m_document->GetClip();
        const auto found = std::find_if(clip.tracks.begin(), clip.tracks.end(),
            [&](const AnimationTrack& track) { return track.relativePath == relativePath; });
        if (found == clip.tracks.end()) {
            AnimationTrack track;
            track.relativePath = relativePath;
            track.objectGuid = selected.GetPtr()->GetGUID().ToString();
            clip.tracks.push_back(std::move(track));
            m_selected = { clip.tracks.size() - 1, 0, 0, 0, true, false };
            m_document->MarkDirty();
        } else {
            found->objectGuid = selected.GetPtr()->GetGUID().ToString();
            m_document->MarkDirty();
        }
        m_status.clear();
    }

    void AnimationEditorPanel::SetPlayhead(float time) {
        m_playing = false;
        m_playhead = std::clamp(time, 0.0f,
            m_document ? m_document->GetClip().duration : 0.0f);
        PreviewAt(m_playhead);
    }

    void AnimationEditorPanel::ToggleRecordMode() {
        if (m_recordMode) {
            m_recordMode = false;
            m_status = "Record mode stopped. The clip is still in preview.";
            return;
        }

        UpdateTargetLink();
        if (!m_targetAvailable) {
            m_status = "Select the object to animate before enabling Record.";
            return;
        }
        m_recordMode = true;
        m_playing = false;
        CapturePreviewState();
        PreviewAt(m_playhead);
        RecordCurrentTransform();
    }

    void AnimationEditorPanel::DrawTransformControls() {
        HierarchyObject::Ref selected = GUIManager::GetInstance().GetSelectedObject();
        Transform* transform = selected.GetPtr() ? selected.GetPtr()->GetTransform() : nullptr;
        if (!transform) {
            ImGui::Separator();
            ImGui::TextDisabled("Select a hierarchy object with a Transform to animate it.");
            return;
        }
        if (!m_targetAvailable) {
            ImGui::TextDisabled("Link an AnimationComponent target before editing animation properties.");
            return;
        }

        ImGui::Separator();
        ImGui::Text("Animated Object: %s", selected.GetPtr()->GetName().c_str());
        glm::vec3 position = transform->GetLocalPosition();
        glm::vec3 rotation = transform->GetEulerAnglesDegrees();
        glm::vec3 scale = transform->GetLocalScale();
        const bool positionChanged = ImGui::DragFloat3("Position", glm::value_ptr(position), 0.1f);
        const bool rotationChanged = ImGui::DragFloat3("Rotation", glm::value_ptr(rotation), 0.1f);
        const bool scaleChanged = ImGui::DragFloat3("Scale", glm::value_ptr(scale), 0.01f);
        if (positionChanged || rotationChanged || scaleChanged) {
            transform->SetPosition(position);
            transform->SetEulerAnglesDegrees(rotation);
            transform->SetScale(scale);
            transform->SyncPhysics();
            AnimationEditor::RecordingContext::NotifyTransformChanged(transform);
            if (!m_recordMode)
                m_status = "Transform changed outside Record mode. Enable Record to save it as a keyframe.";
        }
    }

    bool AnimationEditorPanel::RecordTransform(Transform* transform) {
        if (!transform || !m_document) return false;
        HierarchyObject::Ref selected = transform->GetOwner();
        if (!selected) return false;
        if (!m_targetAvailable) {
            UpdateTargetLink();
            if (!m_targetAvailable) return false;
        }

        const std::string relativePath = AnimationComponent::GetRelativePath(m_target, selected);
        if (relativePath.empty()) {
            m_status = "The edited object is outside the animation target hierarchy.";
            return false;
        }

        auto& tracks = m_document->GetClip().tracks;
        auto trackIt = std::find_if(tracks.begin(), tracks.end(),
            [&](const AnimationTrack& track) { return track.relativePath == relativePath; });
        if (trackIt == tracks.end()) {
            AnimationTrack track;
            track.relativePath = relativePath;
            track.objectGuid = selected.GetPtr()->GetGUID().ToString();
            tracks.push_back(std::move(track));
            trackIt = tracks.end() - 1;
        } else {
            trackIt->objectGuid = selected.GetPtr()->GetGUID().ToString();
        }

        const glm::vec3 values[] = {
            transform->GetLocalPosition(),
            transform->GetEulerAnglesDegrees(),
            transform->GetLocalScale()
        };
        const auto write = [this](AnimationCurve& curve, float value) {
            auto key = std::find_if(curve.keys.begin(), curve.keys.end(),
                [this](const AnimationKeyframe& existing) {
                    return std::abs(existing.time - m_playhead) < 0.0001f;
                });
            if (key == curve.keys.end()) curve.keys.push_back({m_playhead, value});
            else key->value = value;
            SortKeys(curve);
        };
        for (int group = 0; group < 3; ++group) {
            for (int channel = 0; channel < 3; ++channel) {
                AnimationCurve* curve = GetCurve(
                    static_cast<std::size_t>(trackIt - tracks.begin()), group, channel);
                if (curve) write(*curve, values[group][channel]);
            }
        }
        m_document->MarkDirty();
        const std::size_t trackIndex = static_cast<std::size_t>(trackIt - tracks.begin());
        m_selected = {trackIndex, 0, 0, 0, true, false};
        if (AnimationCurve* curve = GetCurve(trackIndex, 0, 0)) {
            const auto recorded = std::find_if(curve->keys.begin(), curve->keys.end(),
                [this](const AnimationKeyframe& key) {
                    return std::abs(key.time - m_playhead) < 0.0001f;
                });
            if (recorded != curve->keys.end()) {
                m_selected.key = static_cast<std::size_t>(recorded - curve->keys.begin());
                m_selected.valid = true;
            }
        }
        m_recordFeedbackUntil = ImGui::GetTime() + 1.5;
        m_status = "Recorded " + selected.GetPtr()->GetName() + " at " +
            std::to_string(m_playhead) + "s (position, rotation, scale).";
        return true;
    }

    void AnimationEditorPanel::RecordCurrentTransform() {
        HierarchyObject::Ref selected = GUIManager::GetInstance().GetSelectedObject();
        if (Transform* transform = selected.GetPtr() ? selected.GetPtr()->GetTransform() : nullptr)
            RecordTransform(transform);
        else
            m_status = "Select an object with a Transform to record.";
    }
}
