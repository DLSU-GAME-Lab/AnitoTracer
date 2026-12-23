#========assimp (model importer)========#
# Debug builds use the release assimp as well: the Debug one is about 20 times slower at reading big models.
# Our own code stays fully debuggable. The one rule this adds: what assimp allocated is freed by assimp, so let
# Assimp::Importer own the scenes it reads and never delete an aiScene (or anything in it) ourselves.
find_package(assimp CONFIG REQUIRED)

# Only for DLLs: a static release library can't be linked into a Debug program with MSVC.
get_target_property(ASSIMP_LIBRARY_TYPE assimp::assimp TYPE)
if(MSVC AND ASSIMP_LIBRARY_TYPE STREQUAL "SHARED_LIBRARY")
    set(ASSIMP_ALWAYS_RELEASE ON)
    set_target_properties(assimp::assimp PROPERTIES MAP_IMPORTED_CONFIG_DEBUG Release)
else()
    set(ASSIMP_ALWAYS_RELEASE OFF)
endif()

# Puts assimp's DLLs next to a program that links it. In Debug builds vcpkg only looks at the debug DLLs, so it misses
# the release assimp, and some of the DLLs assimp needs have the same name in both versions: a debug one left from an
# older build has to be replaced, which is why the files' contents are compared and not their dates.
function(copy_assimp_dlls target)
    if(NOT ASSIMP_ALWAYS_RELEASE)
        return() # vcpkg copies whatever is needed
    endif()

    # The DLLs assimp itself needs. If a program can't start after an assimp update, check this list first.
    set(dlls "$<TARGET_FILE:assimp::assimp>")
    foreach(name kubazip minizip poly2tri pugixml z)
        list(APPEND dlls "$<TARGET_FILE_DIR:assimp::assimp>/${name}.dll")
    endforeach()

    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${dlls} "$<TARGET_FILE_DIR:${target}>"
        COMMENT "Copying the release assimp DLLs"
        VERBATIM
    )
endfunction()
