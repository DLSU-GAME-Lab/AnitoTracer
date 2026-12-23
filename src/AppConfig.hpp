#pragma once

struct AppConfig {
    inline static bool release = false;
    inline static std::string entry_project = "";
    inline static std::string entry_scene = "";
    inline static int renderer = -1; //-1 = no override
    inline static bool single_thread = false; //the main thread also renders and draws the UI, to look for threading bugs
} appConfig;