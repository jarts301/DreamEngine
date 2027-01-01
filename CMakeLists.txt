cmake_minimum_required(VERSION 3.25)

project(DreamEngine VERSION 0.5.0 LANGUAGES CXX)

# The engine's version is the one above (ADR 0045, 0048); vcpkg.json repeats it, and games made
# with `dream new` get their manifest from it, so the two must agree. While the engine is 0.x,
# raise the minor version whenever a change can break games, so an older SDK is refused by
# find_package rather than failing later.
file(READ "${PROJECT_SOURCE_DIR}/vcpkg.json" _dream_manifest)
string(JSON _dream_manifest_version GET "${_dream_manifest}" version-semver)
if(NOT _dream_manifest_version STREQUAL PROJECT_VERSION)
    message(FATAL_ERROR "vcpkg.json says version ${_dream_manifest_version}, but "
                        "CMakeLists.txt says ${PROJECT_VERSION}: make them the same.")
endif()
unset(_dream_manifest)
unset(_dream_manifest_version)

# The full version, which the engine reports and the SDK records: a release's, such as 0.3.0-beta.2,
# which tools/release_version.py works out and the release workflow passes in; an installed SDK's,
# from the file the install wrote; or the line above, for any other build (docs/release-plan.md).
set(DREAM_RELEASE_VERSION "" CACHE STRING
    "The release's full version, such as 0.3.0-beta.2; empty for the version in project()")
set(_dream_version_file "${PROJECT_SOURCE_DIR}/cmake/DreamEngineVersion.txt")
if(NOT DREAM_RELEASE_VERSION STREQUAL "")
    set(DREAM_FULL_VERSION "${DREAM_RELEASE_VERSION}")
elseif(EXISTS "${_dream_version_file}")
    file(STRINGS "${_dream_version_file}" DREAM_FULL_VERSION LIMIT_COUNT 1)
else()
    set(DREAM_FULL_VERSION "${PROJECT_VERSION}")
endif()
unset(_dream_version_file)
if(NOT DREAM_FULL_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)(-beta\\.[0-9]+)?$")
    message(FATAL_ERROR "The engine's version, '${DREAM_FULL_VERSION}', isn't one: it is x.y.z or "
                        "x.y.z-beta.n.")
endif()
set(DREAM_VERSION_MAJOR ${CMAKE_MATCH_1})
set(DREAM_VERSION_MINOR ${CMAKE_MATCH_2})
set(DREAM_VERSION_PATCH ${CMAKE_MATCH_3})
# A release in this line: the same major and minor, at the line's patch or later.
if(NOT DREAM_VERSION_MAJOR EQUAL PROJECT_VERSION_MAJOR OR
   NOT DREAM_VERSION_MINOR EQUAL PROJECT_VERSION_MINOR OR
   DREAM_VERSION_PATCH LESS PROJECT_VERSION_PATCH)
    message(FATAL_ERROR "The engine's version, ${DREAM_FULL_VERSION}, isn't in the line "
                        "${PROJECT_VERSION} that CMakeLists.txt names.")
endif()

option(DREAM_BUILD_TESTS "Build the engine's tests" ${PROJECT_IS_TOP_LEVEL})
option(DREAM_BUILD_SAMPLES "Build the sample programs" ${PROJECT_IS_TOP_LEVEL})
# The samples' checks on each graphics backend need a GPU, which build servers don't have, so CTest
# never runs them. Off leaves them out of a build of everything (ADR 0153).
option(DREAM_BUILD_GPU_CHECKS "Build the samples' checks that need a GPU" ON)
option(DREAM_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
# Off ships textures as their source PNGs, for checking whether a problem comes from cooking.
option(DREAM_COOK_TEXTURES "Cook game textures into compressed KTX2 files" ON)
option(DREAM_COOK_MODELS "Make models' levels of detail at build time (ADR 0042)" ON)
# Which profiler records the zones is chosen in the project configuration. OFF removes the zones
# from the engine and games altogether, for builds that ship. See docs/adr/0015-profiling.md.
option(DREAM_PROFILING "Compile profiling zones into the engine and games" ON)
# Where Xcode's Metal Toolchain is installed (ADR 0091).
option(DREAM_METAL_LIBRARIES "Compile Metal shaders into libraries at build time" ON)
# Builds only games' dedicated servers (ADR 0117), as the linux-server preset does for a server's
# container, so the build needs none of the libraries that only drawing, sound and input use: of
# the tools, only dream_pack, which packs a server's assets.
option(DREAM_SERVERS_ONLY "Build only games' dedicated servers" OFF)
# The editor (ADR 0046), a program like a game, built where the build is for the build machine.
option(DREAM_BUILD_EDITOR "Build the editor" ${PROJECT_IS_TOP_LEVEL})
# Off when a game builds the engine through find_package, so the game's own install doesn't copy it.
option(DREAM_INSTALL_SDK "Install the SDK with cmake --install (ADR 0045)" ${PROJECT_IS_TOP_LEVEL})

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# CMake adds /EHsc by default. Removing it here avoids a flag conflict with the no-exceptions
# setting in dream_configure_target.
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

include(cmake/DreamSanitizers.cmake)
include(cmake/DreamTargets.cmake)
include(cmake/DreamModules.cmake)
include(cmake/DreamGame.cmake)
include(cmake/DreamStories.cmake)

if(DREAM_BUILD_TESTS)
    enable_testing()
    find_package(doctest CONFIG QUIET)
    if(NOT doctest_FOUND)
        message(FATAL_ERROR
            "doctest was not found, which usually means this build is not using vcpkg. "
            "Configure with a CMake preset and make sure VCPKG_ROOT is set; see README.md.")
    endif()

    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_module_config_reader
            COMMAND ${CMAKE_COMMAND} -P "${PROJECT_SOURCE_DIR}/cmake/tests/module_config_test.cmake")
        add_test(NAME dream_stage_assets
            COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${PROJECT_BINARY_DIR}/stage_assets_test"
                -P "${PROJECT_SOURCE_DIR}/cmake/tests/stage_assets_test.cmake")
        add_test(NAME dream_asset_database
            COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${PROJECT_BINARY_DIR}/asset_database_test"
                -P "${PROJECT_SOURCE_DIR}/cmake/tests/asset_database_test.cmake")
        add_test(NAME dream_game_variables
            COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${PROJECT_BINARY_DIR}/game_variables_test"
                "-DGENERATOR=${CMAKE_GENERATOR}" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                -P "${PROJECT_SOURCE_DIR}/cmake/tests/game_variables_test.cmake")
        # The script that runs one texture cook, with its timeout (ADR 0116).
        add_test(NAME dream_cook_texture
            COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${PROJECT_BINARY_DIR}/cook_texture_test"
                -P "${PROJECT_SOURCE_DIR}/cmake/tests/cook_texture_test.cmake")
        # The servers' vcpkg.json (ADR 0117) and the sanitizers' (ADR 0142) keep to the engine's
        # baseline and libraries.
        add_test(NAME dream_server_manifest
            COMMAND ${CMAKE_COMMAND} "-DSOURCE=${PROJECT_SOURCE_DIR}"
                -P "${PROJECT_SOURCE_DIR}/cmake/tests/server_manifest_test.cmake")
        # The full version find_package sees in an installed SDK (docs/release-plan.md).
        add_test(NAME dream_sdk_version
            COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${PROJECT_BINARY_DIR}/sdk_version_test"
                -P "${PROJECT_SOURCE_DIR}/cmake/tests/sdk_version_test.cmake")
        # Merging game modules' Info.plist and entitlements fragments, with plutil (ADR 0106).
        if(CMAKE_HOST_APPLE)
            add_test(NAME dream_apple_plist
                COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${PROJECT_BINARY_DIR}/apple_plist_test"
                    -P "${PROJECT_SOURCE_DIR}/cmake/tests/apple_plist_test.cmake")
        endif()
    endif()
endif()

add_subdirectory(core)
add_subdirectory(interfaces)
add_subdirectory(libraries)
add_subdirectory(runtime)

if(DREAM_BUILD_ALL_MODULES)
    dream_add_all_modules()
endif()
if(DREAM_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()

# Tools that run on the build machine, such as packing a PC game's assets, and `dream`, which makes
# new game projects.
if(DREAM_SERVERS_ONLY)
    add_subdirectory(tools/pack)
    # The relay (ADR 0123), a server of the engine's own, for its container.
    add_subdirectory(tools/relay)
elseif(NOT CMAKE_CROSSCOMPILING)
    # First, as every game's SPIR-V shaders and icon go through them (ADR 0078, 0138).
    add_subdirectory(tools/shader_relax)
    add_subdirectory(tools/icon_cook)
    add_subdirectory(tools/pack)
    add_subdirectory(tools/dream)
    add_subdirectory(tools/relay)
    if(DREAM_BUILD_EDITOR)
        add_subdirectory(tools/editor)
    endif()
    # Cross-compiled builds, such as Android's, take it from vcpkg instead (ADR 0042).
    if(DREAM_COOK_MODELS)
        add_subdirectory(tools/model_cook)
    endif()
    add_subdirectory(tools/atlas_cook)
endif()

if(DREAM_BUILD_SAMPLES)
    add_subdirectory(samples)
endif()

if(DREAM_SANITIZE)
    dream_fail_tests_on_reports("${PROJECT_SOURCE_DIR}")
endif()

# The SDK (ADR 0045): `cmake --install <build> --prefix <folder>` copies the engine's sources there,
# which a game in its own repository builds through find_package(DreamEngine), and the `dream` tool
# into its bin folder. The engine's own tests come along but stay off in a game's build; the samples
# and build folders don't come.
if(DREAM_INSTALL_SDK)
    install(FILES CMakeLists.txt vcpkg.json LICENSE README.md DESTINATION .)
    # The SDK's full version, which a game's build of it, find_package and `dream version` report.
    file(WRITE "${PROJECT_BINARY_DIR}/DreamEngineVersion.txt" "${DREAM_FULL_VERSION}\n")
    install(FILES "${PROJECT_BINARY_DIR}/DreamEngineVersion.txt" DESTINATION cmake)
    install(DIRECTORY cmake core docs interfaces libraries modules runtime templates tools
        DESTINATION .
        PATTERN "__pycache__" EXCLUDE
        PATTERN "*.pyc" EXCLUDE
        # What someone who hosts from this copy of the sources keeps there, secrets among it (ADR
        # 0130): git ignores it, and an SDK must never carry it.
        REGEX "/online/production/(secrets|backups|\\.env)$" EXCLUDE)
endif()
