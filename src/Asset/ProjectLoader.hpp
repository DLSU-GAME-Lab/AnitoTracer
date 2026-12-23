#pragma once


#include <filesystem>
#include "File/Parser.hpp"
#include <fstream>
#include <string>

#include "AssetPipeline.hpp"
#include "FileDialogue.hpp"
#include "HierarchyManager.hpp"
#include "ProjectSettings.hpp"
#include "ProjectSceneLoadManager.hpp"

#include <iostream>

class ProjectLoader {
	inline static std::filesystem::path currentProjectDir;
	inline static std::filesystem::path currentSceneFile;
	inline static std::filesystem::path currentProjectFile;
	inline static std::string projectEntryScene;
	inline static ProjectSettings projectSettings;
	// TODO: Replace static loader state with an instance/service that owns the active project session.
	inline static std::filesystem::path pendingSceneFile;
	inline static bool pendingNewScene = false;
	inline static std::filesystem::path pendingProjectDirectory;
	inline static gbe::SerializedData savedSceneData;
	inline static bool hasSavedSceneData = false;

public:
	using LoadRequestId = ProjectSceneLoadManager::RequestId;

	inline static std::filesystem::path GetCurrentProjectDir() { return currentProjectDir; }
	inline static std::filesystem::path GetCurrentSceneFile() { return currentSceneFile; }
	inline static std::filesystem::path GetCurrentProjectFile() { return currentProjectFile; }
	inline static ProjectSettings& GetProjectSettings() { return projectSettings; }
	inline static bool CanQuickSave() { return !currentSceneFile.empty(); }

	inline static bool CreateProject(const std::filesystem::path& projectDirectory) {
		if (projectDirectory.empty() || !std::filesystem::is_directory(projectDirectory)) {
			return false;
		}
		if (!currentProjectFile.empty() && !SaveProject()) {
			return false;
		}

		const std::string projectName = projectDirectory.filename().string().empty()
			? "Project"
			: projectDirectory.filename().string();
		const auto projectFile = projectDirectory / (projectName + ".aproject");
		const auto sceneFile = projectDirectory / "Main.ascene";

		ProjectInfo projectInfo;
		projectInfo.entryscene = sceneFile.filename().string();
		projectInfo.settings = ProjectSettings{};
		if (!WriteProjectInfo(projectFile, projectInfo)) {
			return false;
		}

		CreateNewSceneNow();
		HierarchyManager::GetInstance().SerializeToFile(sceneFile);
		currentProjectDir = projectDirectory;
		currentSceneFile = sceneFile;
		currentProjectFile = projectFile;
		projectEntryScene = projectInfo.entryscene;
		projectSettings = projectInfo.settings;
		AudioManager::GetInstance().ApplyVolumes(projectSettings.audio.master_volume, 
			projectSettings.audio.bgm_volume, projectSettings.audio.sfx_volume); // Apply saved volumes on load
		AssetPipeline::IncludeProjectFolder(currentProjectDir);
		savedSceneData = HierarchyManager::GetInstance().Serialize();
		hasSavedSceneData = true;
		return true;
	}

	inline static void RequestCreateProject(const std::filesystem::path& projectDirectory) {
		if (projectDirectory.empty() || !std::filesystem::is_directory(projectDirectory)) {
			return;
		}

		if (!std::filesystem::is_empty(projectDirectory)) {
			pendingProjectDirectory = projectDirectory;
			return;
		}

		CreateProject(projectDirectory);
	}

	inline static bool HasPendingProjectCreation() { return !pendingProjectDirectory.empty(); }
	inline static std::filesystem::path GetPendingProjectDirectory() { return pendingProjectDirectory; }

	inline static void ResolvePendingProjectCreation(bool proceed) {
		const auto projectDirectory = pendingProjectDirectory;
		pendingProjectDirectory.clear();
		if (proceed) {
			CreateProject(projectDirectory);
		}
	}

	inline static std::filesystem::path GetAbsolutePath(const std::filesystem::path& relativePath) {
		return std::filesystem::absolute(currentProjectDir / relativePath);
	}

	inline static bool IsCurrentSceneDirty() {
		// TODO: Query a centralized change-tracking service instead of serializing the entire hierarchy.
		return hasSavedSceneData &&
			HierarchyManager::GetInstance().Serialize().serialized_variables !=
			savedSceneData.serialized_variables;
	}

	inline static bool QuickSave() {
		if (currentSceneFile.empty()) {
			const std::string outPath = gbe::FileDialogue::GetFilePath(gbe::FileDialogue::SAVE, "ascene");
			if (outPath.empty()) {
				return false;
			}
			return SaveSceneAs(outPath);
		}
		HierarchyManager::GetInstance().QuickSave();
		savedSceneData = HierarchyManager::GetInstance().Serialize();
		hasSavedSceneData = true;
		return SaveProject();
	}

	inline static bool SaveSceneAs(const std::filesystem::path& path) {
		if (path.empty()) return false;
		currentSceneFile = std::filesystem::absolute(path).lexically_normal();
		HierarchyManager::GetInstance().SerializeToFile(currentSceneFile);
		savedSceneData = HierarchyManager::GetInstance().Serialize();
		hasSavedSceneData = true;
		return SaveProject();
	}

	inline static bool SaveProject() {
		if (currentProjectFile.empty()) {
			return true;
		}

		ProjectInfo projectInfo;
		projectInfo.entryscene = projectEntryScene;
		projectInfo.settings = projectSettings;
		return WriteProjectInfo(currentProjectFile, projectInfo);
	}

	inline static void RequestSceneLoad(const std::filesystem::path& path) {
		// TODO: Move load requests and save/discard policy into a scene-session controller.
		if (path.empty()) return;
		const auto target = path.is_absolute() ? path.lexically_normal() : GetAbsolutePath(path);
		if (target != currentSceneFile && IsCurrentSceneDirty()) {
			pendingNewScene = false;
			pendingSceneFile = target;
			return;
		}
		LoadSceneNow(target);
	}

	inline static void RequestCreateNewScene() {
		if (IsCurrentSceneDirty()) {
			pendingSceneFile.clear();
			pendingNewScene = true;
			return;
		}
		CreateNewSceneNow();
	}

	inline static void CreateNewScene() {
		RequestCreateNewScene();
	}

	inline static bool HasPendingSceneLoad() { return !pendingSceneFile.empty() || pendingNewScene; }
	inline static std::filesystem::path GetPendingSceneFile() { return pendingSceneFile; }
	inline static bool IsPendingNewScene() { return pendingNewScene; }

	inline static void ResolvePendingSceneLoad(bool saveChanges) {
		if (!HasPendingSceneLoad()) return;
		const auto target = pendingSceneFile;
		const bool shouldCreateNewScene = pendingNewScene;
		pendingSceneFile.clear();
		pendingNewScene = false;
		if (saveChanges) QuickSave();
		if (shouldCreateNewScene) {
			CreateNewSceneNow();
			return;
		}
		LoadSceneNow(target);
	}

	inline static void CancelPendingSceneLoad() {
		pendingSceneFile.clear();
		pendingNewScene = false;
	}

	// Loads the project file and its entry scene. The files are read on a job thread (ProjectSceneLoadManager); the call
	// returns once they are applied.
	static inline void LoadProject(std::filesystem::path path) {
		if(path.empty()) return;

		path = std::filesystem::absolute(path).lexically_normal();
		ProjectSceneLoadManager::GetInstance().LoadProject(path, MakeLoadHandlers(true));
	}

	// Loads a scene file into the hierarchy without making it the current scene: the current scene file and the state
	// that decides whether the scene is dirty stay as they were. For reloading the current scene after play and for
	// scene changes at runtime.
	static inline void LoadSceneFile(const std::filesystem::path& path) {
		if (path.empty()) return;
		ProjectSceneLoadManager::GetInstance().LoadScene(path, MakeLoadHandlers(false));
	}

	// The same two, started now and applied later: the file is read in the background and the call returns at once.
	// WaitForLoad applies it (main thread). Requests are applied in the order they were made.
	static inline LoadRequestId BeginLoadProject(std::filesystem::path path) {
		if (path.empty()) return ProjectSceneLoadManager::kNoRequest;

		path = std::filesystem::absolute(path).lexically_normal();
		return ProjectSceneLoadManager::GetInstance().BeginProjectLoad(path, MakeLoadHandlers(true));
	}

	static inline LoadRequestId BeginLoadSceneFile(std::filesystem::path path) {
		if (path.empty()) return ProjectSceneLoadManager::kNoRequest;
		return ProjectSceneLoadManager::GetInstance().BeginSceneLoad(std::move(path), MakeLoadHandlers(false));
	}

	// True if the request completed
	static inline bool WaitForLoad(LoadRequestId id) {
		return id != ProjectSceneLoadManager::kNoRequest && ProjectSceneLoadManager::GetInstance().Wait(id);
	}

private:
	inline static bool WriteProjectInfo(const std::filesystem::path& path, const ProjectInfo& projectInfo) {
		std::ofstream projectStream(path);
		if (!projectStream) {
			std::cerr << "Failed to open project file for writing: " << path << std::endl;
			return false;
		}

		projectStream << gbe::Parser::ExportClassStr(projectInfo) << '\n';
		if (!projectStream) {
			std::cerr << "Failed to write project file: " << path << std::endl;
			return false;
		}
		return true;
	}

	inline static void CreateNewSceneNow() {
		HierarchyManager::GetInstance().CreateNewScene();
		currentSceneFile.clear();
		savedSceneData = HierarchyManager::GetInstance().Serialize();
		hasSavedSceneData = true;
	}

	inline static void LoadSceneNow(const std::filesystem::path& path) {
		ProjectSceneLoadManager::GetInstance().LoadScene(path.lexically_normal(), MakeLoadHandlers(true));
	}

	// What applying a file that ProjectSceneLoadManager has read means here. Called on the main thread. With
	// trackAsCurrentScene the scene becomes the current scene and the dirty tracking starts from it.
	inline static ProjectSceneLoadManager::Handlers MakeLoadHandlers(bool trackAsCurrentScene) {
		ProjectSceneLoadManager::Handlers handlers;
		handlers.applyProject = [](const std::filesystem::path& file, ProjectInfo&& info) {
			return ApplyProjectInfo(file, std::move(info));
		};
		if (trackAsCurrentScene) {
			handlers.applyScene = [](const std::filesystem::path& file, gbe::SerializedData&& data) {
				ApplyCurrentScene(file, std::move(data));
			};
		}
		else {
			handlers.applyScene = [](const std::filesystem::path& file, gbe::SerializedData&& data) {
				HierarchyManager::GetInstance().LoadScene(file, std::move(data));
			};
		}
		handlers.sceneFailed = [](const std::filesystem::path&, const std::string&) {
			// The hierarchy is as it was. An editor with no camera is the one thing it must not be left with
			HierarchyManager::GetInstance().EnsureEditorCameraExists();
		};
		return handlers;
	}

	inline static bool ApplyProjectInfo(const std::filesystem::path& path, ProjectInfo&& info) {
		if (path != currentProjectFile && !currentProjectFile.empty() && !SaveProject()) {
			return false;
		}

		currentProjectDir = path.parent_path();
		currentSceneFile = std::filesystem::absolute(currentProjectDir / info.entryscene).lexically_normal();
		currentProjectFile = path;
		projectEntryScene = info.entryscene;
		projectSettings = info.settings;
		AudioManager::GetInstance().ApplyVolumes(projectSettings.audio.master_volume,
			projectSettings.audio.bgm_volume, projectSettings.audio.sfx_volume); // Apply saved volumes on load

		AssetPipeline::IncludeProjectFolder(currentProjectDir);
		return true;
	}

	inline static void ApplyCurrentScene(const std::filesystem::path& path, gbe::SerializedData&& data) {
		currentSceneFile = path.lexically_normal();
		HierarchyManager::GetInstance().LoadScene(currentSceneFile, std::move(data));
		savedSceneData = HierarchyManager::GetInstance().Serialize();
		hasSavedSceneData = true;
	}
};