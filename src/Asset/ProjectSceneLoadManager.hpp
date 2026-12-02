#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "ProjectSettings.hpp"
#include "SerializedData.hpp"

// What a project file (.aproject) holds.
struct ProjectInfo {
	std::string entryscene;
	ProjectSettings settings;
};

// Loads project files and scene files without the engine waiting for the disk and the parser.
//
// Reading and parsing a file is slow and touches no engine object, so it runs on a job thread (AssetJobLoader).
// Applying what was read changes the project and the hierarchy, so it runs on the main thread. A request is made,
// the file is read in the background, and the result is applied when the main thread asks for it (Wait) or once
// a frame (Pump). Requests are applied in the order they were made, whichever file is read first.
//
//   auto& loads = ProjectSceneLoadManager::GetInstance();
//   auto id = loads.BeginProjectLoad(file, handlers);   // returns at once; the job thread starts reading
//   ... other start-up work ...
//   loads.Wait(id);                                     // applies the project, then its entry scene
//
// What applying means is the caller's (Handlers): this class only knows files and threads, not the hierarchy.
//
// Events (EventDefines.hpp, FileLoadEventArgs), all on the main thread:
//   BeginProjectLoad    EVENT_PROJECT_LOAD_STARTED
//   applying it         EVENT_PROJECT_LOAD_COMPLETED or EVENT_PROJECT_LOAD_FAILED, and then, for the project's entry scene,
//                       EVENT_SCENE_LOAD_STARTED and EVENT_SCENE_LOAD_COMPLETED or EVENT_SCENE_LOAD_FAILED
//   BeginSceneLoad      EVENT_SCENE_LOAD_STARTED
//   applying it         EVENT_SCENE_LOAD_COMPLETED or EVENT_SCENE_LOAD_FAILED
// A file that can't be read or parsed, or a handler that throws, ends in the FAILED event and leaves the project and the
// scene as they were. Before ThreadManager::Initialize the files are read on the calling thread, so nothing differs but the speed.
//
// Everything here is for the main thread.
class ProjectSceneLoadManager {
public:
	using RequestId = std::uint64_t;
	static constexpr RequestId kNoRequest = 0;

	enum class State {
		Unknown,   // never heard of it, or forgotten (only the last 64 finished requests are remembered)
		Pending,   // being read, or read and waiting its turn to be applied
		Completed, // everything it asked for is applied
		Failed     // a file could not be read or applied; whatever was applied before stays applied
	};

	// What applying a request does. Called on the main thread, in request order.
	struct Handlers {
		// A project file was read. Take it over: project folder, settings, assets. False refuses it (the load fails).
		std::function<bool(const std::filesystem::path& projectFile, ProjectInfo&& info)> applyProject;
		// A scene file was read: make it the hierarchy. For a project request this is its entry scene.
		std::function<void(const std::filesystem::path& sceneFile, gbe::SerializedData&& data)> applyScene;
		// Optional: a scene file could not be read. The hierarchy is untouched; make sure what must exist does.
		std::function<void(const std::filesystem::path& sceneFile, const std::string& error)> sceneFailed;
	};

	static ProjectSceneLoadManager& GetInstance();

	// ---- Asking for loads. Return at once, with an id for Wait and GetState (kNoRequest if refused) ----

	// Reads the project file, and then the scene it names as its entry scene, on a job thread.
	RequestId BeginProjectLoad(std::filesystem::path projectFile, Handlers handlers);
	// Reads one scene file on a job thread.
	RequestId BeginSceneLoad(std::filesystem::path sceneFile, Handlers handlers);

	// ---- Applying them ----

	// Waits for the request, applying it and every request made before it. True if it completed.
	// A job thread that has not finished is waited for (other loads that are ready are committed meanwhile).
	bool Wait(RequestId id);
	// Waits for every request made so far. True if none of the requests it applied failed.
	bool WaitAll();
	// Applies the oldest request if it has been read, at most one per call. Once a frame: AnitoTracer_App::Update does.
	std::size_t Pump();

	// Begin and Wait in one: the call returns when the file is applied. True if it completed.
	bool LoadProject(std::filesystem::path projectFile, Handlers handlers);
	bool LoadScene(std::filesystem::path sceneFile, Handlers handlers);

	// ---- Looking ----

	State GetState(RequestId id) const;
	std::size_t GetPendingCount() const { return m_Queue.size(); }

	// Drops what has not been applied and refuses further requests. Before ThreadManager::Shutdown.
	void Shutdown();

private:
	struct ReadResult;
	struct Request;

	ProjectSceneLoadManager() = default;
	ProjectSceneLoadManager(const ProjectSceneLoadManager&) = delete;
	ProjectSceneLoadManager& operator=(const ProjectSceneLoadManager&) = delete;

	RequestId BeginLoad(bool isProject, std::filesystem::path file, Handlers handlers, bool readHere);
	bool LoadNow(bool isProject, std::filesystem::path file, Handlers handlers);
	static ReadResult ReadFiles(bool isProject, const std::filesystem::path& file);

	void OnRead(RequestId id, ReadResult&& result);
	void FailRead(Request& request, std::string error);
	void ApplyFront();
	void Apply(Request& request);
	bool ApplyScene(Request& request, bool announce);
	void Record(RequestId id, State state);
	bool IsPending(RequestId id) const;
	bool CheckMainThread(const char* what) const;

	std::deque<std::shared_ptr<Request>> m_Queue; // in the order the requests were made; the front is applied next
	std::deque<std::pair<RequestId, State>> m_Finished;
	RequestId m_NextId = 0;
	int m_ApplyDepth = 0; // above 0 while a handler runs: a handler can't wait for anything that needs the queue
	bool m_ShuttingDown = false;
	std::size_t m_Failures = 0; // requests that ended Failed, for WaitAll
};
