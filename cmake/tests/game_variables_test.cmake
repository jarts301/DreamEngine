# Checks what DreamGame.cmake gives a game in a project of its own, which adds the engine as a
# subdirectory, as find_package(DreamEngine) does: plain variables set there don't reach it. Run
# with -DOUTPUT=<an empty folder to use> -DGENERATOR=<CMake's> -DMAKE_PROGRAM=<its build tool>.

if(NOT DEFINED OUTPUT)
    message(FATAL_ERROR "game_variables_test.cmake needs OUTPUT")
endif()
get_filename_component(engine "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

# Configures a project with `code` after the engine's part, with no compiler, as nothing is built.
function(configure_game name code out_result out_errors)
    set(dir "${OUTPUT}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(WRITE "${dir}/engine/CMakeLists.txt" "include(\"${engine}/cmake/DreamGame.cmake\")\n")
    file(WRITE "${dir}/CMakeLists.txt" "cmake_minimum_required(VERSION 3.25)
project(game LANGUAGES NONE)
add_subdirectory(engine)
${code}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${dir}" -B "${dir}/build" -G "${GENERATOR}"
            "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}"
        RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE errors)
    set(${out_result} "${result}" PARENT_SCOPE)
    set(${out_errors} "${errors}" PARENT_SCOPE)
endfunction()

configure_game(menu_assets [==[
if(NOT EXISTS "${DREAM_SETTINGS_MENU_ASSETS}/dream/settings_menu.rml")
    message(FATAL_ERROR "DREAM_SETTINGS_MENU_ASSETS is '${DREAM_SETTINGS_MENU_ASSETS}'")
endif()
]==] result errors)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "A game doesn't see the settings menu's assets: ${errors}")
endif()

configure_game(empty_assets [==[
dream_add_game(game SOURCES game.cpp CONFIG dream.toml ASSETS assets "${MISSPELLED}")
]==] result errors)
if(result EQUAL 0 OR NOT errors MATCHES "empty folder in its ASSETS")
    message(FATAL_ERROR "An empty assets folder wasn't refused: ${errors}")
endif()

# Two folders with the same texture: the later one's is cooked, once, and what an earlier build
# cooked and this one doesn't is removed.
set(cook_textures [==[
include("${DREAM_TEST_ENGINE}/cmake/DreamModuleConfig.cmake")
file(WRITE "${CMAKE_SOURCE_DIR}/dream.toml"
    "[modules.windows]\ntexture_decoder = [\"ktx\"]\n")
file(WRITE "${CMAKE_SOURCE_DIR}/engine_assets/textures/crate.png" "engine")
file(WRITE "${CMAKE_SOURCE_DIR}/engine_assets/textures/wall.png" "engine")
file(WRITE "${CMAKE_SOURCE_DIR}/game_assets/textures/crate.png" "game")
set(made "${CMAKE_BINARY_DIR}/made")
file(WRITE "${made}/textures/crate.ktx2" "made before")
file(WRITE "${made}/textures/deleted.ktx2" "made before")
file(WRITE "${made}/models/deleted.lods" "made before")
set(DREAM_PLATFORM windows)
set(DREAM_KTX "${CMAKE_COMMAND}")
add_custom_target(game)
_dream_cook_textures(game "${made}" dream.toml cooked
    "${CMAKE_SOURCE_DIR}/engine_assets" "${CMAKE_SOURCE_DIR}/game_assets")
_dream_remove_stale_assets(game "${made}")
file(GLOB_RECURSE left RELATIVE "${made}" "${made}/*")
if(NOT cooked OR NOT left STREQUAL "textures/crate.ktx2")
    message(FATAL_ERROR "Cooked: ${cooked}, and left: ${left}")
endif()
get_target_property(outputs game DREAM_GENERATED_ASSETS)
list(LENGTH outputs count)
if(NOT count EQUAL 2)
    message(FATAL_ERROR "Cooks ${outputs}")
endif()
]==])
configure_game(cook_textures "set(DREAM_TEST_ENGINE \"${engine}\")\n${cook_textures}" result errors)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Textures aren't cooked as they should be: ${errors}")
endif()
if(EXISTS "${OUTPUT}/cook_textures/build/build.ninja")
    file(READ "${OUTPUT}/cook_textures/build/build.ninja" build)
    if(NOT build MATCHES "game_assets/textures/crate.png" OR
       build MATCHES "engine_assets/textures/crate.png")
        message(FATAL_ERROR "The later folder's texture isn't the one that is cooked")
    endif()
endif()

message(STATUS "Games see what DreamGame.cmake gives them")
