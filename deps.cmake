set(FETCHCONTENT_BASE_DIR "${CMAKE_SOURCE_DIR}/thirdparty")

#========Diligent========#
FetchContent_Declare(
    DiligentCore
    SYSTEM
    GIT_REPOSITORY https://github.com/DiligentGraphics/DiligentCore.git
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/DiligentEngine/DiligentCore"
    GIT_TAG 7cd667b06703516ac210779cd1919bd174afd0b9
    GIT_SHALLOW OFF
    UPDATE_COMMAND "" 
)
FetchContent_Declare(
    DiligentTools
    SYSTEM
    GIT_REPOSITORY https://github.com/DiligentGraphics/DiligentTools.git
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/DiligentEngine/DiligentTools"
    GIT_TAG a65fe94e0f12e680c81ea86fe2ebe0de6b867b4b
    GIT_SHALLOW OFF
    GIT_SUBMODULES_RECURSE ON
)
FetchContent_Declare(
    DiligentFX
    SYSTEM
    GIT_REPOSITORY https://github.com/DiligentGraphics/DiligentFX.git
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/DiligentEngine/DiligentFX"
    GIT_TAG eb616a8e30efa5193baba71ff1edae85bc6230a1
    GIT_SHALLOW OFF
    UPDATE_COMMAND "" 
)
# FORCE DILIGENT ENGINE TO USE DYNAMIC CRT
set(DILIGENT_MSVC_CRT_LINKAGE "Dynamic" CACHE STRING "Force Diligent to use dynamic CRT" FORCE)

#FetchContent_MakeAvailable(DiligentCore DiligentTools DiligentFX)

FetchContent_MakeAvailable(DiligentCore)

FetchContent_GetProperties(DiligentTools)
#All this just to get the docking functionality of imgui GDI
# Locked to one commit: newer versions remove old names, which can break our build without any change on our side.
# To update ImGui, put a newer commit from https://github.com/ocornut/imgui/commits/docking here, then build and check the editor.
set(ANITO_IMGUI_COMMIT "b8287e786bd5003f5c9f6e41949a2bf9f66ed819") # 1.93.2 WIP, docking branch, 2026-12-23
if(NOT diligenttools_POPULATED)
    FetchContent_Populate(DiligentTools)

    set(ANITO_IMGUI_DIR "${diligenttools_SOURCE_DIR}/ThirdParty/imgui")
    set(ANITO_IMGUI_CURRENT "")
    if(EXISTS "${ANITO_IMGUI_DIR}")
        execute_process(
            COMMAND git rev-parse HEAD
            WORKING_DIRECTORY "${ANITO_IMGUI_DIR}"
            OUTPUT_VARIABLE ANITO_IMGUI_CURRENT
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
    endif()

    # Only download when the folder holds another version, such as the one that comes with DiligentTools.
    if(NOT ANITO_IMGUI_CURRENT STREQUAL ANITO_IMGUI_COMMIT)
        message(STATUS "Downloading ImGui ${ANITO_IMGUI_COMMIT}")
        file(REMOVE_RECURSE "${ANITO_IMGUI_DIR}")
        file(MAKE_DIRECTORY "${ANITO_IMGUI_DIR}")
        execute_process(
            COMMAND git init --quiet
            WORKING_DIRECTORY "${ANITO_IMGUI_DIR}"
            COMMAND_ERROR_IS_FATAL ANY
        )
        execute_process(
            COMMAND git fetch --quiet --depth 1 https://github.com/ocornut/imgui.git ${ANITO_IMGUI_COMMIT}
            WORKING_DIRECTORY "${ANITO_IMGUI_DIR}"
            COMMAND_ERROR_IS_FATAL ANY
        )
        execute_process(
            COMMAND git -c advice.detachedHead=false checkout --quiet ${ANITO_IMGUI_COMMIT}
            WORKING_DIRECTORY "${ANITO_IMGUI_DIR}"
            COMMAND_ERROR_IS_FATAL ANY
        )
    endif()

    add_subdirectory(${diligenttools_SOURCE_DIR} ${diligenttools_BINARY_DIR})
endif()

FetchContent_MakeAvailable(DiligentFX)

#========Native File Dialog Extended========#
FetchContent_Declare(nfd
    SYSTEM
    GIT_REPOSITORY https://github.com/btzy/nativefiledialog-extended.git
    GIT_TAG v1.2.1
    GIT_SHALLOW ON
    UPDATE_COMMAND ""
)
# Built manually: nfd's own CMake compares against "PLATFORM_WIN32", which Diligent defines as a variable, leaving the target empty.
FetchContent_GetProperties(nfd)
if(NOT nfd_POPULATED)
    FetchContent_Populate(nfd)
endif()
add_library(nfd STATIC "${nfd_SOURCE_DIR}/src/nfd_win.cpp")
target_include_directories(nfd PUBLIC "${nfd_SOURCE_DIR}/src/include")

#========glaze========#
FetchContent_Declare(glaze
    SYSTEM
    GIT_REPOSITORY https://github.com/stephenberry/glaze.git
    GIT_TAG v2.6.9
    UPDATE_COMMAND "" 
)
FetchContent_MakeAvailable(glaze)
add_compile_definitions(NOMINMAX)

#========ANTLR4 C++ runtime========#
# Must match the generator jar version downloaded by setup.bat (ANTLR_VERSION).
set(ANTLR_BUILD_CPP_TESTS OFF CACHE BOOL "" FORCE)
set(ANTLR_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ANTLR_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(WITH_STATIC_CRT OFF CACHE BOOL "" FORCE) # Match project's dynamic CRT
FetchContent_Declare(antlr4
    SYSTEM
    GIT_REPOSITORY https://github.com/antlr/antlr4.git
    GIT_TAG 4.13.2
    GIT_SHALLOW ON
    SOURCE_SUBDIR runtime/Cpp
    UPDATE_COMMAND ""
)
FetchContent_MakeAvailable(antlr4)
target_include_directories(antlr4_static SYSTEM PUBLIC "${antlr4_SOURCE_DIR}/runtime/Cpp/runtime/src")
target_compile_definitions(antlr4_static PUBLIC ANTLR4CPP_STATIC)
# ANTLR 4.13.2 omits <chrono> in ProfilingATNSimulator.cpp, which newer MSVC no longer includes transitively.
if(MSVC)
    target_compile_options(antlr4_static PRIVATE /FIchrono)
endif()

set(ANTLR_JAR "${CMAKE_SOURCE_DIR}/antlr-4.13.2-complete.jar" CACHE FILEPATH "ANTLR generator jar")

