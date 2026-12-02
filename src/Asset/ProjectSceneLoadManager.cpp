#include "ProjectSceneLoadManager.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <system_error>

#include "Args/FileLoadEventArgs.hpp"
#include "AssetJobLoader.hpp"
#include "EventDefines.hpp"
#include "File/Parser.hpp"
#include "LoadProgress.hpp"
#include "ThreadManager.hpp"

namespace {
	using Clock = std::chrono::steady_clock;

	constexpr std::size_t kRemembered = 64; // finished requests GetState can still tell about

	double SecondsSince(Clock::time_point start)
	{
		return std::chrono::duration<double>(Clock::now() - start).count();
	}

	// Thread safe: reads one file into target
	template <typename T>
	bool ReadFile(const std::filesystem::path& file, T& target, std::string& error)
	{
		std::error_code code;
		if (!std::filesystem::is_regular_file(file, code)) {
			error = "the file does not exist";
			return false;
		}
		if (!gbe::Parser::PopulateClass(target, file)) {
			error = "the file could not be parsed";
			return false;
		}
		return true;
	}

	void Raise(const char* eventName, std::uint64_t id, LoadFileKind kind, const std::filesystem::path& file,
		std::string error = {}, double readSeconds = 0.0, double applySeconds = 0.0)
	{
		gbe::EventSystem::DispatchTo(eventName,
			std::make_unique<FileLoadEventArgs>(id, kind, file.string(), std::move(error), readSeconds, applySeconds));
	}

	struct DepthGuard {
		int& depth;
		explicit DepthGuard(int& value) : depth(value) { ++depth; }
		~DepthGuard() { --depth; }
	};

	bool OnMainThread()
	{
		// Before Initialize and after Shutdown there is no other thread
		const ThreadManager& threads = ThreadManager::GetInstance();
		return !threads.IsInitialized() || threads.IsMainThread();
	}
}

// What the job thread read
struct ProjectSceneLoadManager::ReadResult {
	bool projectRead = false;
	std::string projectError;
	ProjectInfo project;
	double projectSeconds = 0.0;

	std::filesystem::path scenePath; // the request's scene, or the project's entry scene
	bool sceneRead = false;
	std::string sceneError;
	gbe::SerializedData scene;
	std::size_t sceneItems = 0; // the objects and components the scene file holds
	double sceneSeconds = 0.0;
};

struct ProjectSceneLoadManager::Request {
	RequestId id = kNoRequest;
	bool isProject = false;
	std::filesystem::path file; // the project file, or the scene file
	Handlers handlers;
	AssetJobLoader::Ticket<ReadResult> ticket; // empty when the file was read on the calling thread
	bool ready = false;                        // result is filled in
	ReadResult result;
};

ProjectSceneLoadManager& ProjectSceneLoadManager::GetInstance()
{
	static ProjectSceneLoadManager instance;
	return instance;
}

bool ProjectSceneLoadManager::CheckMainThread(const char* what) const
{
	if (OnMainThread()) return true;
	std::cerr << "[Loading] ProjectSceneLoadManager::" << what << " is for the main thread only" << std::endl;
	return false;
}

// ---- The job thread's half ----

ProjectSceneLoadManager::ReadResult ProjectSceneLoadManager::ReadFiles(bool isProject, const std::filesystem::path& file)
{
	ReadResult result;

	if (isProject) {
		const auto start = Clock::now();
		result.projectRead = ReadFile(file, result.project, result.projectError);
		result.projectSeconds = SecondsSince(start);
		if (!result.projectRead) return result;

		// The project names its scene relative to its own folder
		result.scenePath = std::filesystem::absolute(file.parent_path() / result.project.entryscene).lexically_normal();
	}
	else {
		result.scenePath = file;
	}

	const auto start = Clock::now();
	result.sceneRead = ReadFile(result.scenePath, result.scene, result.sceneError);
	if (result.sceneRead) {
		// Every object and component is a "__type" entry (AutoSerializer_Vector): that is how many the scene will create
		for (const auto& entry : result.scene.serialized_variables) {
			const std::string& key = entry.first;
			if (key.size() > 7 && key.compare(key.size() - 7, 7, ".__type") == 0) ++result.sceneItems;
		}
	}
	result.sceneSeconds = SecondsSince(start);
	return result;
}

// ---- Asking ----

ProjectSceneLoadManager::RequestId ProjectSceneLoadManager::BeginProjectLoad(std::filesystem::path projectFile, Handlers handlers)
{
	return BeginLoad(true, std::move(projectFile), std::move(handlers), false);
}

ProjectSceneLoadManager::RequestId ProjectSceneLoadManager::BeginSceneLoad(std::filesystem::path sceneFile, Handlers handlers)
{
	return BeginLoad(false, std::move(sceneFile), std::move(handlers), false);
}

ProjectSceneLoadManager::RequestId ProjectSceneLoadManager::BeginLoad(bool isProject, std::filesystem::path file, Handlers handlers, bool readHere)
{
	if (!CheckMainThread(isProject ? "BeginProjectLoad" : "BeginSceneLoad")) return kNoRequest;
	if (m_ShuttingDown) return kNoRequest;

	auto request = std::make_shared<Request>();
	request->id = ++m_NextId;
	request->isProject = isProject;
	request->file = std::move(file);
	request->handlers = std::move(handlers);
	m_Queue.push_back(request);

	const RequestId id = request->id;
	const std::filesystem::path path = request->file;
	Raise(isProject ? EVENT_PROJECT_LOAD_STARTED : EVENT_SCENE_LOAD_STARTED, id,
		isProject ? LoadFileKind::Project : LoadFileKind::Scene, path);

	if (readHere || !ThreadManager::GetInstance().IsInitialized()) {
		try {
			request->result = ReadFiles(isProject, path);
			request->ready = true;
		}
		catch (const std::exception& exception) {
			FailRead(*request, exception.what());
		}
		return id;
	}

	// The commit only hands the result to the request: applying it is the main thread's own business, outside any commit
	request->ticket = AssetJobLoader::GetInstance().Load(
		std::string(isProject ? "read project " : "read scene ") + path.filename().string(),
		[isProject, path] { return ReadFiles(isProject, path); },
		[id](ReadResult&& result) { ProjectSceneLoadManager::GetInstance().OnRead(id, std::move(result)); });
	return id;
}

void ProjectSceneLoadManager::OnRead(RequestId id, ReadResult&& result)
{
	// Not found: the manager was shut down while the file was being read
	for (const auto& request : m_Queue) {
		if (request->id == id) {
			request->result = std::move(result);
			request->ready = true;
			return;
		}
	}
}

void ProjectSceneLoadManager::FailRead(Request& request, std::string error)
{
	if (error.empty()) error = "unknown error";
	if (request.isProject) {
		request.result.projectRead = false;
		request.result.projectError = std::move(error);
	}
	else {
		request.result.sceneRead = false;
		request.result.sceneError = std::move(error);
	}
	request.ready = true;
}

// ---- Applying ----

bool ProjectSceneLoadManager::Wait(RequestId id)
{
	if (!CheckMainThread("Wait")) return false;
	if (m_ApplyDepth > 0) {
		// The request that is being applied was taken off the queue, and what is behind it must wait its turn
		std::cerr << "[Loading] Wait called from inside a load handler: not waiting" << std::endl;
		return GetState(id) == State::Completed;
	}

	while (IsPending(id)) {
		Request& front = *m_Queue.front();
		if (!front.ready) {
			// Waiting also commits the other loads that are ready, so the main thread is never idle
			const bool waited = front.ticket.IsValid() && front.ticket.Wait();
			if (!front.ready) {
				// Not read: the job threw, or the wait was refused. Either way no result is coming
				FailRead(front, waited || !front.ticket.IsValid() ? "no result" : front.ticket.GetError());
			}
		}
		ApplyFront();
	}
	return GetState(id) == State::Completed;
}

bool ProjectSceneLoadManager::WaitAll()
{
	if (!CheckMainThread("WaitAll")) return false;
	if (m_Queue.empty()) return true;

	const std::size_t failuresBefore = m_Failures;
	Wait(m_Queue.back()->id);
	return m_Failures == failuresBefore;
}

std::size_t ProjectSceneLoadManager::Pump()
{
	if (m_Queue.empty() || m_ApplyDepth > 0 || !OnMainThread()) return 0;

	Request& front = *m_Queue.front();
	if (!front.ready && front.ticket.IsValid()) {
		// Handing the result over is a commit, which the loader runs on the main thread when it is asked to: ask now
		// instead of relying on whoever pumps it first, but only for a moment, since this is a frame's time
		AssetJobLoader::GetInstance().Pump(std::chrono::microseconds(2000));
	}
	if (!front.ready) {
		if (front.ticket.IsValid() && front.ticket.HasFailed()) {
			FailRead(front, front.ticket.GetError());
		}
		else {
			return 0; // still being read
		}
	}

	ApplyFront();
	return 1;
}

bool ProjectSceneLoadManager::LoadProject(std::filesystem::path projectFile, Handlers handlers)
{
	return LoadNow(true, std::move(projectFile), std::move(handlers));
}

bool ProjectSceneLoadManager::LoadScene(std::filesystem::path sceneFile, Handlers handlers)
{
	return LoadNow(false, std::move(sceneFile), std::move(handlers));
}

bool ProjectSceneLoadManager::LoadNow(bool isProject, std::filesystem::path file, Handlers handlers)
{
	if (m_ApplyDepth == 0) {
		const RequestId id = BeginLoad(isProject, std::move(file), std::move(handlers), false);
		return id != kNoRequest && Wait(id);
	}

	// Asked from inside a handler (a scene that loads another): the handler that is running can't wait for the queue, so
	// the file is read here and applied at once, ahead of whatever is queued
	const RequestId id = BeginLoad(isProject, std::move(file), std::move(handlers), true);
	if (id == kNoRequest) return false;

	const auto found = std::find_if(m_Queue.begin(), m_Queue.end(), [id](const auto& request) { return request->id == id; });
	if (found == m_Queue.end()) return false;
	const std::shared_ptr<Request> request = *found;
	m_Queue.erase(found);

	DepthGuard guard(m_ApplyDepth);
	Apply(*request);
	return GetState(id) == State::Completed;
}

void ProjectSceneLoadManager::ApplyFront()
{
	const std::shared_ptr<Request> request = std::move(m_Queue.front());
	m_Queue.pop_front();

	DepthGuard guard(m_ApplyDepth);
	Apply(*request);
}

void ProjectSceneLoadManager::Apply(Request& request)
{
	ReadResult& read = request.result;

	if (request.isProject) {
		if (!read.projectRead) {
			Raise(EVENT_PROJECT_LOAD_FAILED, request.id, LoadFileKind::Project, request.file, read.projectError, read.projectSeconds);
			Record(request.id, State::Failed);
			return;
		}

		std::cout << "[Loading] Project " << request.file.filename().string() << ": read, loading its assets and its scene" << std::endl;

		const auto start = Clock::now();
		bool applied = false;
		std::string error;
		try {
			applied = !request.handlers.applyProject || request.handlers.applyProject(request.file, std::move(read.project));
			if (!applied) error = "the project was not taken over";
		}
		catch (const std::exception& exception) {
			error = exception.what();
		}
		catch (...) {
			error = "unknown error";
		}

		if (!applied) {
			Raise(EVENT_PROJECT_LOAD_FAILED, request.id, LoadFileKind::Project, request.file, error, read.projectSeconds, SecondsSince(start));
			Record(request.id, State::Failed);
			return;
		}
		Raise(EVENT_PROJECT_LOAD_COMPLETED, request.id, LoadFileKind::Project, request.file, {}, read.projectSeconds, SecondsSince(start));
	}

	// A scene request announced its scene when it was made; a project's entry scene is only known now
	Record(request.id, ApplyScene(request, request.isProject) ? State::Completed : State::Failed);
}

bool ProjectSceneLoadManager::ApplyScene(Request& request, bool announce)
{
	ReadResult& read = request.result;
	if (announce) {
		Raise(EVENT_SCENE_LOAD_STARTED, request.id, LoadFileKind::Scene, read.scenePath);
	}

	if (!read.sceneRead) {
		Raise(EVENT_SCENE_LOAD_FAILED, request.id, LoadFileKind::Scene, read.scenePath, read.sceneError, read.sceneSeconds);
		if (request.handlers.sceneFailed) {
			try {
				request.handlers.sceneFailed(read.scenePath, read.sceneError);
			}
			catch (const std::exception& exception) {
				std::cerr << "[Loading] The handler for a scene that could not be read threw: " << exception.what() << std::endl;
			}
		}
		return false;
	}

	const auto start = Clock::now();
	std::string error;
	try {
		// Counts the objects and components as the scene creates them, and says so on the console
		gbe::LoadProgress::Scope progress("Scene " + read.scenePath.filename().string(), read.sceneItems, "objects and components");
		if (request.handlers.applyScene) request.handlers.applyScene(read.scenePath, std::move(read.scene));
	}
	catch (const std::exception& exception) {
		error = exception.what();
		if (error.empty()) error = "unknown error";
	}
	catch (...) {
		error = "unknown error";
	}

	if (!error.empty()) {
		Raise(EVENT_SCENE_LOAD_FAILED, request.id, LoadFileKind::Scene, read.scenePath, error, read.sceneSeconds, SecondsSince(start));
		return false;
	}
	Raise(EVENT_SCENE_LOAD_COMPLETED, request.id, LoadFileKind::Scene, read.scenePath, {}, read.sceneSeconds, SecondsSince(start));
	return true;
}

// ---- Looking ----

bool ProjectSceneLoadManager::IsPending(RequestId id) const
{
	return std::any_of(m_Queue.begin(), m_Queue.end(), [id](const auto& request) { return request->id == id; });
}

ProjectSceneLoadManager::State ProjectSceneLoadManager::GetState(RequestId id) const
{
	if (IsPending(id)) return State::Pending;
	for (const auto& [finishedId, state] : m_Finished) {
		if (finishedId == id) return state;
	}
	return State::Unknown;
}

void ProjectSceneLoadManager::Record(RequestId id, State state)
{
	if (state == State::Failed) ++m_Failures;
	m_Finished.emplace_back(id, state);
	if (m_Finished.size() > kRemembered) m_Finished.pop_front();
}

void ProjectSceneLoadManager::Shutdown()
{
	m_ShuttingDown = true;
	m_Queue.clear(); // a file still being read is dropped when its job finishes
}
