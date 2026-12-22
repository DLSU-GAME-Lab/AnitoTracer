#include "ScriptEditorPanel.hpp"

#include "FileOpeners/FileOpener.hpp"
#include "ScriptEditor/TextSearch.hpp"
#include "ScriptEditor/Utf8.hpp"
#include "ScriptParser.hpp"
#include "ScriptRegistry.hpp"
#include "imgui.h"

#include <algorithm>
#include <iostream>
#include <sstream>

namespace Diligent
{
    ScriptEditorPanel::ScriptEditorPanel(const std::string& name) : BasePanel(name)
    {
        m_Environment.getClipboard = [] {
            const char* text = ImGui::GetClipboardText();
            return text ? std::string(text) : std::string();
        };
        m_Environment.setClipboard = [](const std::string& text) { ImGui::SetClipboardText(text.c_str()); };
        m_Environment.reportStatus = [this](const std::string& status) { m_Status = status; };
        m_Environment.completionWords = [] {
            std::vector<std::string> words;
            for (const auto& [name, descriptor] : ScriptRegistry::GetInstance().GetScripts())
            {
                words.push_back(name);
                words.insert(words.end(), descriptor.methods.begin(), descriptor.methods.end());
                for (const ScriptField& field : descriptor.fields) words.push_back(field.name);
            }
            return words;
        };
    }

    ScriptEditorPanel::Tab* ScriptEditorPanel::FindTab(const std::filesystem::path& path)
    {
        for (auto& tab : m_Tabs)
            if (tab->document->GetPath() == path)
                return tab.get();
        return nullptr;
    }

    bool ScriptEditorPanel::OpenFile(const std::filesystem::path& path)
    {
        const std::filesystem::path normalized = FileOpeners::NormalizePath(path);

        Tab* tab = FindTab(normalized);
        if (!tab)
        {
            auto document = std::make_unique<ScriptEditor::EditorDocument>();
            if (!document->Load(normalized))
            {
                m_Status = "Failed to open " + normalized.filename().string();
                Open();
                return false;
            }
            auto created = std::make_unique<Tab>();
            created->document = std::move(document);
            tab = created.get();
            m_Tabs.push_back(std::move(created));
        }

        m_Status.clear();
        m_TabToSelect = tab;
        Open();
        m_FocusEditorRequested = true;
        return true;
    }

    void ScriptEditorPanel::Draw()
    {
        if (!m_IsVisible) return;

        const bool open = ImGui::Begin(m_Name.c_str(), &m_IsVisible, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

        if (open)
        {
            if (m_Tabs.empty())
            {
                ImGui::TextDisabled("No scripts open.");
                if (!m_Status.empty()) ImGui::TextUnformatted(m_Status.c_str());
            }
            else
                DrawTabs();
            DrawCloseConfirmation();
        }
        ImGui::End();
    }

    void ScriptEditorPanel::DrawTabs()
    {
        if (!ImGui::BeginTabBar("##ScriptTabs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll))
            return;

        Tab* closeRequested = nullptr;
        for (auto& tab : m_Tabs)
        {
            ImGuiTabItemFlags flags = ImGuiTabItemFlags_None;
            if (tab->document->IsDirty()) flags |= ImGuiTabItemFlags_UnsavedDocument;
            if (m_TabToSelect == tab.get()) flags |= ImGuiTabItemFlags_SetSelected;

            // "###" keeps the tab identity stable when the title changes.
            const std::string label = tab->document->GetDisplayName() + "###" + tab->document->GetPath().string();
            bool keepOpen = true;
            if (ImGui::BeginTabItem(label.c_str(), &keepOpen, flags))
            {
                DrawTabContent(*tab);
                ImGui::EndTabItem();
                if (m_TabToSelect == tab.get()) m_TabToSelect = nullptr;
            }
            if (!keepOpen) closeRequested = tab.get();
        }
        ImGui::EndTabBar();

        if (closeRequested) RequestClose(*closeRequested);
    }

    void ScriptEditorPanel::DrawTabContent(Tab& tab)
    {
        ScriptEditor::EditorViewState& state = tab.viewState;
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false) &&
            ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        {
            state.findOpen = true;
            state.findFocus = true;
            const auto& selection = tab.document->GetSelection();
            const auto range = selection.Range();
            if (selection.HasSelection() && range.begin.line == range.end.line)
                state.findQuery = tab.document->GetBuffer().Line(range.begin.line)
                    .substr(range.begin.column, range.end.column - range.begin.column);
        }
        if (state.findOpen) DrawFindBar(tab);
        else state.findFieldActive = false;

        const float statusHeight = ImGui::GetFrameHeightWithSpacing();
        ImVec2 size = ImGui::GetContentRegionAvail();
        size.y = std::max(1.0f, size.y - statusHeight);

        const bool takeFocus = m_FocusEditorRequested && (!m_TabToSelect || m_TabToSelect == &tab);
        m_View.Draw(*tab.document, tab.viewState, m_Environment, size, takeFocus);
        if (takeFocus) m_FocusEditorRequested = false;
        DrawStatusBar(tab);
    }

    void ScriptEditorPanel::DrawFindBar(Tab& tab)
    {
        using namespace ScriptEditor;
        EditorViewState& state = tab.viewState;
        EditorDocument& document = *tab.document;

        const auto jump = [&](bool forward, bool fromSelectionStart)
        {
            const auto range = document.GetSelection().Range();
            const TextPosition from = forward && !fromSelectionStart ? range.end : range.begin;
            if (const auto match = TextSearch::Find(document.GetBuffer(), state.findQuery, from, forward))
                document.SelectRange(*match);
        };

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Find");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        if (state.findFocus)
        {
            ImGui::SetKeyboardFocusHere();
            state.findFocus = false;
        }
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", state.findQuery.c_str());
        const bool enter = ImGui::InputText("##find", buffer, sizeof(buffer), ImGuiInputTextFlags_EnterReturnsTrue);
        const bool edited = ImGui::IsItemEdited();
        if (edited) state.findQuery = buffer;
        state.findFieldActive = ImGui::IsItemActive() || enter;

        if (edited) jump(true, true);
        if (enter)
        {
            jump(!ImGui::GetIO().KeyShift, false);
            state.findFocus = true;
        }

        ImGui::SameLine();
        if (ImGui::SmallButton("Prev")) jump(false, false);
        ImGui::SameLine();
        if (ImGui::SmallButton("Next")) jump(true, false);
        ImGui::SameLine();
        const int count = TextSearch::CountMatches(document.GetBuffer(), state.findQuery);
        if (!state.findQuery.empty()) ImGui::TextDisabled("%d match%s", count, count == 1 ? "" : "es");
        ImGui::SameLine();
        const bool escape = state.findFieldActive && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (ImGui::SmallButton("X") || escape)
        {
            state.findOpen = false;
            state.findFieldActive = false;
            m_FocusEditorRequested = true;
        }
    }

    void ScriptEditorPanel::DrawStatusBar(const Tab& tab) const
    {
        const auto& buffer = tab.document->GetBuffer();
        const auto caret = tab.document->GetSelection().caret;
        const int column = ScriptEditor::Utf8::CountCodepoints(buffer.Line(caret.line), caret.column) + 1;
        ImGui::TextDisabled("Ln %d, Col %d", caret.line + 1, column);
        ImGui::SameLine();
        if (ImGui::SmallButton("Print Optimized Code")) PrintOptimizedCode(tab);
        if (!m_Status.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("|  %s", m_Status.c_str());
        }
    }

    // Debug aid: compiles the tab's current (possibly unsaved) text and prints the optimized C++
    // that would be handed to the transpiler.
    void ScriptEditorPanel::PrintOptimizedCode(const Tab& tab) const
    {
        const std::filesystem::path& path = tab.document->GetPath();
        std::vector<std::string> errors;
        const auto scripts = ScriptParser::Parse(tab.document->GetBuffer().GetText(), path, errors);

        std::cout << "===== Optimized code: " << path.filename().string() << " =====" << std::endl;
        for (const std::string& error : errors) std::cout << error << std::endl;
        for (const ScriptDescriptor& script : scripts)
        {
            if (script.cppSource.empty()) continue;
            std::cout << "--- component " << script.name << " ---" << std::endl;
            // #line directives only map compiler errors back to the source; they add noise here.
            std::istringstream lines(script.cppSource);
            for (std::string line; std::getline(lines, line);)
                if (line.rfind("#line", 0) != 0) std::cout << line << '\n';
            std::cout.flush();
        }
        std::cout << "===== End optimized code =====" << std::endl;
    }

    void ScriptEditorPanel::RequestClose(Tab& tab)
    {
        if (tab.document->IsDirty())
        {
            m_Status.clear();
            m_TabPendingClose = &tab;
            m_OpenCloseConfirmation = true;
        }
        else
        {
            CloseTab(&tab);
        }
    }

    void ScriptEditorPanel::CloseTab(const Tab* tab)
    {
        m_Tabs.erase(std::remove_if(m_Tabs.begin(), m_Tabs.end(), [tab](const auto& t) { return t.get() == tab; }), m_Tabs.end());
        if (m_TabToSelect == tab) m_TabToSelect = nullptr;
        if (m_TabPendingClose == tab) m_TabPendingClose = nullptr;
    }

    void ScriptEditorPanel::DrawCloseConfirmation()
    {
        const char* popupId = "Unsaved Changes##ScriptEditor";
        if (m_OpenCloseConfirmation)
        {
            ImGui::OpenPopup(popupId);
            m_OpenCloseConfirmation = false;
        }

        if (!ImGui::BeginPopupModal(popupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;

        Tab* pending = nullptr;
        for (auto& tab : m_Tabs)
            if (tab.get() == m_TabPendingClose) pending = tab.get();

        if (!pending)
        {
            ImGui::CloseCurrentPopup();
        }
        else
        {
            ImGui::Text("Save changes to %s before closing?", pending->document->GetDisplayName().c_str());
            if (ImGui::Button("Save"))
            {
                if (pending->document->Save())
                {
                    CloseTab(pending);
                    ImGui::CloseCurrentPopup();
                }
                else m_Status = "Failed to save " + pending->document->GetDisplayName();
            }
            if (!m_Status.empty()) ImGui::TextUnformatted(m_Status.c_str());
            ImGui::SameLine();
            if (ImGui::Button("Discard"))
            {
                CloseTab(pending);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel"))
            {
                m_TabPendingClose = nullptr;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
}
