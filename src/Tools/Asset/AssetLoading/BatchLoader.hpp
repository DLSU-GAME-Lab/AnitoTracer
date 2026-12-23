#pragma once

#include <iostream>
#include <vector>
#include <string>
#include <filesystem>
#include <functional>
#include <algorithm>
#include <type_traits>

#include "../Organization/SingletonMacro.hpp"
#include "../IAsset.hpp"
#include "AssetDatabase.hpp"

#include "File/Parser.hpp"

namespace fs = std::filesystem;

namespace gbe {

    class BatchLoader {
        SINGLETON_MACRO_DEFAULT(BatchLoader);
    public:
        enum class MetaNamingStrategy {
            AppendToFilename,   // model.obj -> model.obj.gbe
            ReplaceExtension    // model.obj -> model.gbe
        };

        struct CategoryConfig {
            std::string name;
            std::vector<std::string> sourceExtensions;
            std::string metaSuffix;
            bool isDeferred = false;
            MetaNamingStrategy namingStrategy = MetaNamingStrategy::AppendToFilename;

            std::function<void(const fs::path& sourcePath, const fs::path& metaPath)> loader;

            // Optional. Starts the slow part of loading a file in the background, so the loader finds it done
            std::function<void(const fs::path& sourcePath)> prefetch;
        };

        template <typename TMeta>
        static void RegisterCategory(
            const std::string& categoryName,
            const std::vector<std::string>& sourceExtensions,
            const std::string& metaSuffix,
            std::function<TMeta*(const fs::path& sourcePath)> loader = nullptr,
            bool isDeferred = false,
            MetaNamingStrategy namingStrategy = MetaNamingStrategy::AppendToFilename,
            // Called for every matching file before any is loaded, and again by PrefetchDirectory. Must be harmless to repeat.
            std::function<void(const fs::path& sourcePath)> prefetch = nullptr)
        {
            static_assert(std::is_base_of_v<IAsset, TMeta>, "TMeta template argument must derive from gbe::IAsset");

            CategoryConfig config;
            config.name = categoryName;
            config.sourceExtensions = sourceExtensions;
            config.metaSuffix = metaSuffix;
            config.isDeferred = isDeferred;
            config.namingStrategy = namingStrategy;
            config.prefetch = std::move(prefetch);

            config.loader = [loader](const fs::path& sourcePath, const fs::path& metaPath) {
                if (!loader) {
                    return;
                }
                const bool hasMeta = fs::exists(metaPath);
                auto* existing = AssetDatabase::GetAssetByPath(sourcePath);
                TMeta metadata = {};
                GUID assignedGuid;
                if (hasMeta) {
                    if (!Parser::PopulateClass(metadata, metaPath) || metadata.GetGUID() == GUID::Empty()) {
                        std::cerr << "[BATCHLOADER] Invalid metadata; leaving it untouched: " << metaPath << std::endl;
                        return;
                    }
                    assignedGuid = metadata.GetGUID();
                }
                else {
                    assignedGuid = existing ? existing->GetGUID() : GUID::Generate();
                }

                TMeta* newdata = loader(sourcePath);

                if(!newdata)
                {
                    std::cerr << "Loader and asset exists but loader failed to Load Asset." << std::endl;
                    return;
                }

                // Initial setup
                newdata->SetPath(sourcePath);
                newdata->SetMetaPath(metaPath);

                assignedGuid = AssetDatabase::RegisterAsset(newdata, assignedGuid);
                if (assignedGuid == GUID::Empty()) return;

                if (!hasMeta) {
                    metadata.SetGUID(assignedGuid);
                    auto relativeSource = AssetDatabase::LocalizePath(sourcePath);
                    auto relativeMeta = AssetDatabase::LocalizePath(metaPath);
                    metadata.SetPath(relativeSource.empty() ? sourcePath : relativeSource);
                    metadata.SetMetaPath(relativeMeta.empty() ? metaPath : relativeMeta);
                    std::ofstream file(metaPath);
                    if (!file || !(file << Parser::ExportClassStr(metadata) << '\n') || !file.flush()) {
                        std::cerr << "[BATCHLOADER] Failed to write metadata: " << metaPath << std::endl;
                        if (!existing) AssetDatabase::UnregisterAsset(assignedGuid);
                    }
                }
            };

            GetInstance().m_categories.push_back(config);
        }

        // Lets the categories that can prefetch start on every matching file in the directory, without loading anything.
        // LoadAssetsFromDirectory does this itself first; calling it earlier gives the background work a head start.
        static void PrefetchDirectory(const fs::path& directory) {
            if (!fs::exists(directory) || !fs::is_directory(directory)) return;
            PrefetchFiles(GetAllFilepaths(directory));
        }

        // Phase 3: Load registered assets
        static void LoadAssetsFromDirectory(const fs::path& directory) {
            if (!fs::exists(directory) || !fs::is_directory(directory)) return;

            auto filepaths = GetAllFilepaths(directory);
            PrefetchFiles(filepaths);
            std::vector<std::pair<const CategoryConfig*, fs::path>> deferredLoads;

            // How many there are to load, so each line can say how far it has got
            const std::size_t total = CountLoads(filepaths);
            std::size_t started = 0;
            if (total > 0) {
                std::cout << "[BATCHLOADER] " << total << " asset" << (total == 1 ? "" : "s") << " to load from " << directory << std::endl;
            }

            auto load = [&](const CategoryConfig& cat, const fs::path& filepath) {
                const fs::path metaPath = BuildMetaPath(filepath, cat);
                std::cout << "[BATCHLOADER] Loading " << ++started << "/" << total << ": " << metaPath << std::endl;
                cat.loader(filepath, metaPath);
            };

            for (const auto& filepath : filepaths) {
                for (const auto& cat : GetInstance().m_categories) {
                    if (!cat.loader || !Matches(filepath, cat)) continue;
                    if (cat.isDeferred) deferredLoads.push_back({ &cat, filepath });
                    else load(cat, filepath);
                }
            }
            for (const auto& [cat, filepath] : deferredLoads) load(*cat, filepath);
        }

        static void ReloadDirectory(const fs::path& directory)
        {
            LoadAssetsFromDirectory(directory);
        }

        static void RescanProjectDirectory(const fs::path& directory)
        {
            AssetDatabase::BeginProjectRescan();
            struct ProjectLoadScope {
                ~ProjectLoadScope() { AssetDatabase::EndProjectLoad(); }
            } scope;
            ReloadDirectory(directory);
        }

    private:
        std::vector<CategoryConfig> m_categories;

        static std::vector<fs::path> GetAllFilepaths(const fs::path& directory) {
            std::vector<fs::path> filepaths;
            for (const auto& entry : fs::recursive_directory_iterator(directory)) {
                if (entry.is_regular_file()) {
                    try {
                        // Verify the filename can be safely converted to UTF-8 std::string
                        std::string testConversion = entry.path().filename().string();
                        filepaths.push_back(entry.path());
                    }
                    catch (const std::exception& e) {
                        std::cerr << "[BATCHLOADER] Skipping file with invalid name (likely non-UTF8): " 
                                  << entry.path().parent_path().string() << " - Error: " << e.what() << std::endl;
                    }
                }
            }
            return filepaths;
        }

        // The loads LoadAssetsFromDirectory will make: one for every file and every category that has a loader for it
        static std::size_t CountLoads(const std::vector<fs::path>& filepaths) {
            std::size_t count = 0;
            for (const auto& filepath : filepaths) {
                for (const auto& cat : GetInstance().m_categories) {
                    if (cat.loader && Matches(filepath, cat)) ++count;
                }
            }
            return count;
        }

        static void PrefetchFiles(const std::vector<fs::path>& filepaths) {
            for (const auto& filepath : filepaths) {
                for (const auto& cat : GetInstance().m_categories) {
                    if (cat.prefetch && Matches(filepath, cat)) cat.prefetch(filepath);
                }
            }
        }

        // Is this one of the category's files? Extensions are compared ignoring case.
        static bool Matches(const fs::path& filepath, const CategoryConfig& cat) {
            const std::string ext = filepath.extension().string();
            return std::any_of(cat.sourceExtensions.begin(), cat.sourceExtensions.end(),
                [&ext](const std::string& validExt) { return EqualIgnoreCase(ext, validExt); });
        }

        static fs::path BuildMetaPath(const fs::path& sourcePath, const CategoryConfig& cat) {
            if (cat.namingStrategy == MetaNamingStrategy::AppendToFilename) {
                fs::path result = sourcePath;
                result += cat.metaSuffix;
                return result;
            }
            else {
                return sourcePath.parent_path() / (sourcePath.stem().string() + cat.metaSuffix);
            }
        }

        static bool EqualIgnoreCase(std::string_view a, std::string_view b) {
            return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                [](char c1, char c2) { return std::tolower(c1) == std::tolower(c2); });
        }
    };

} // namespace gbe