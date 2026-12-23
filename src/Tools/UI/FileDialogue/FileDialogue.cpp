#include "FileDialogue.hpp"
#include "ThreadManager.hpp"

#include <nfd.h>
#include <algorithm>
#include <cctype>
#include <string>

namespace {
	std::string ToLower(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	// extensions is one extension or a comma separated list, without dots
	bool HasAnyExtension(const std::string& path, const std::string& extensions)
	{
		const std::string lowerPath = ToLower(path);

		size_t start = 0;
		while (start <= extensions.size()) {
			size_t end = extensions.find(',', start);
			if (end == std::string::npos) end = extensions.size();

			const std::string extension = ToLower(extensions.substr(start, end - start));
			if (!extension.empty() && lowerPath.ends_with(extension)) return true;
			start = end + 1;
		}
		return false;
	}
}

#ifdef _WIN32
#include <windows.h>
#endif

void gbe::FileDialogue::Init()
{
	static bool initialized = false;
	if (initialized)
		return;
	initialized = (NFD_Init() == NFD_OKAY);
}

std::string gbe::FileDialogue::GetFilePath(OpType optype, std::string extension)
{
	// The dialog belongs to the window, so to the main thread, where Init has set up what it needs. Panels ask for it on the UI thread
	ThreadManager& threads = ThreadManager::GetInstance();
	if (!threads.IsMainThread()) {
		return threads.RunOn(EngineThread::Main, "file dialog", [&] { return GetFilePath(optype, extension); });
	}

	std::string outPathStr = "";

	if (!extension.empty() && extension[0] == '.')
		extension.erase(0, 1);

	nfdu8filteritem_t filter[1] = { { "Files", extension.c_str() } };
	const nfdu8filteritem_t* filterList = extension.empty() ? nullptr : filter;
	const nfdfiltersize_t filterCount = extension.empty() ? 0 : 1;

	nfdwindowhandle_t parent = {};
#ifdef _WIN32
	if (HWND hwnd = GetActiveWindow()) {
		parent.type = NFD_WINDOW_HANDLE_TYPE_WINDOWS;
		parent.handle = hwnd;
	}
#endif

	nfdu8char_t* outPath = nullptr;
	nfdresult_t result = NFD_ERROR;

	switch (optype)
	{
	case gbe::FileDialogue::OPEN: {
		nfdopendialogu8args_t args = {};
		args.filterList = filterList;
		args.filterCount = filterCount;
		args.parentWindow = parent;
		result = NFD_OpenDialogU8_With(&outPath, &args);
		break;
	}
	case gbe::FileDialogue::SAVE: {
		nfdsavedialogu8args_t args = {};
		args.filterList = filterList;
		args.filterCount = filterCount;
		args.parentWindow = parent;
		result = NFD_SaveDialogU8_With(&outPath, &args);
		break;
	}
	case gbe::FileDialogue::FOLDER: {
		nfdpickfolderu8args_t args = {};
		args.parentWindow = parent;
		result = NFD_PickFolderU8_With(&outPath, &args);
		break;
	}
	}

	if (result == NFD_OKAY && outPath) {
		outPathStr = outPath;
		NFD_FreePathU8(outPath);
	}

	if (!outPathStr.empty() && !extension.empty())
	{
		if (!HasAnyExtension(outPathStr, extension))
			return "";
	}

	return outPathStr;
}
