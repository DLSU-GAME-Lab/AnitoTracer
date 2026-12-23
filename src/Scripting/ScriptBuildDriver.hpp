#pragma once

#include <chrono>
#include <filesystem>
#include <string>

class ScriptBuildDriver {
public:
    static ScriptBuildDriver& GetInstance();

    void SetProjectDirectory(const std::filesystem::path& projectDirectory);
    // Debounces generated-source changes and runs the platform compiler on a thread of its own (ThreadManager::StartThread).
    void Poll();

private:
    ScriptBuildDriver() = default;

    void StartBuild(const std::filesystem::path& source, const std::filesystem::path& output,
                    const std::filesystem::path& log, std::filesystem::file_time_type sourceTime);

    // What the compiler thread hands to FinishBuild, on the main thread
    struct BuildResult {
        bool succeeded = false;
        bool shuttingDown = false; // the engine is closing: nobody is left to use the DLL
        std::string output;        // what the compiler printed, or why it didn't start
    };
    static BuildResult RunCompiler(std::wstring command, const std::filesystem::path& log);
    void FinishBuild(const BuildResult& result);

    std::filesystem::path m_sourcePath;
    std::filesystem::path m_outputPath;
    std::filesystem::path m_logPath;
    std::filesystem::file_time_type m_observedWrite{};
    std::filesystem::file_time_type m_builtWrite{};
    std::chrono::steady_clock::time_point m_changedAt{};
    std::chrono::steady_clock::time_point m_lastPoll{};
    bool m_building = false;
};
