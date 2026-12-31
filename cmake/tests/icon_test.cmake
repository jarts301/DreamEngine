# Checks games' icons (ADR 0138): what the icon cook tool makes for Windows and Android, that
# dream_add_game refuses an ICON it can't use, saying why, and, on Windows, that a program's icon is
# made again when its image changes, and its details have the game's name. The images are plain squares of one color, made here. Run with
# -DOUTPUT=<an empty folder to use> -DCOOK=<dream_icon_cook> -DCHECK=<dream_icon_check>
# -DGENERATOR=<CMake's> -DMAKE_PROGRAM=<its build tool> -DCOMPILER=<the C++ compiler>.

if(NOT OUTPUT OR NOT COOK OR NOT CHECK)
    message(FATAL_ERROR "icon_test.cmake needs OUTPUT, COOK and CHECK")
endif()
get_filename_component(engine "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")

# Runs a command, and fails unless it succeeds.
function(run)
    execute_process(COMMAND ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(NOT result EQUAL 0)
        list(JOIN ARGN " " command)
        message(FATAL_ERROR "${command}\nfailed (${result}):\n${output}${errors}")
    endif()
endfunction()

run("${CHECK}" make 1024 1024 3366cc "${OUTPUT}/square.png")
run("${CHECK}" make 1500 1500 cc6633 "${OUTPUT}/other.png")
run("${CHECK}" make 1024 1100 3366cc "${OUTPUT}/oblong.png")
run("${CHECK}" make 512 512 3366cc "${OUTPUT}/small.png")
file(WRITE "${OUTPUT}/text.png" "This text is no image, though its name says that it is one.")

# The engine's own icon, for games that name none.
run("${COOK}" windows "${engine}/cmake/icons/dream_engine.png" "${OUTPUT}/engine.ico")

# The tool alone.
foreach(image IN ITEMS "square;3366cc" "other;cc6633")
    list(GET image 0 stem)
    list(GET image 1 color)
    run("${COOK}" windows "${OUTPUT}/${stem}.png" "${OUTPUT}/${stem}.ico")
    run("${CHECK}" ico "${OUTPUT}/${stem}.ico" ${color})
    run("${COOK}" android "${OUTPUT}/${stem}.png" "${OUTPUT}/${stem}_res")
    run("${CHECK}" android "${OUTPUT}/${stem}_res" ${color})
endforeach()
foreach(stem IN ITEMS oblong small text missing)
    execute_process(COMMAND "${COOK}" windows "${OUTPUT}/${stem}.png" "${OUTPUT}/${stem}.ico"
        RESULT_VARIABLE result OUTPUT_QUIET ERROR_QUIET)
    if(result EQUAL 0)
        message(FATAL_ERROR "The tool took ${stem}.png")
    endif()
endforeach()

# A game in a project of its own, which adds the engine as a subdirectory, as
# find_package(DreamEngine) does, and configures with no compiler.
function(refuse_icon stem reason)
    set(dir "${OUTPUT}/refuse_${stem}")
    file(WRITE "${dir}/engine/CMakeLists.txt" "include(\"${engine}/cmake/DreamGame.cmake\")\n")
    file(WRITE "${dir}/CMakeLists.txt" "cmake_minimum_required(VERSION 3.25)
project(game VERSION 1.0.0 LANGUAGES NONE)
add_subdirectory(engine)
dream_add_game(game SOURCES game.cpp CONFIG dream.toml ICON ../${stem}.png)
")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${dir}" -B "${dir}/build" -G "${GENERATOR}"
            "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}"
        RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE errors)
    # CMake wraps its messages, where it likes.
    string(REGEX REPLACE "[ \n]+" " " errors "${errors}")
    if(result EQUAL 0 OR NOT errors MATCHES "game's ICON, [^,]*${stem}.png, ${reason}")
        message(FATAL_ERROR "${stem}.png wasn't refused as it should be:\n${errors}")
    endif()
endfunction()
refuse_icon(missing "doesn't exist")
refuse_icon(text "isn't a PNG image")
refuse_icon(oblong "is 1024x1100: it must be square, and at least 1024x1024")
refuse_icon(small "is 512x512: it must be square, and at least 1024x1024")

# A Windows program, built, and built again with another image. It needs the compiler's environment,
# which a developer prompt sets.
if(NOT CMAKE_HOST_WIN32)
    message(STATUS "Icons are made and checked")
    return()
endif()
if(NOT DEFINED ENV{INCLUDE})
    message(STATUS "Icons are made and checked; not in a developer prompt, so no program was built")
    return()
endif()
set(dir "${OUTPUT}/program")
file(WRITE "${dir}/engine/CMakeLists.txt" "include(\"${engine}/cmake/DreamGame.cmake\")\n")
file(WRITE "${dir}/game.cpp" "int main() { return 0; }\n")
file(COPY_FILE "${OUTPUT}/square.png" "${dir}/icon.png")
file(WRITE "${dir}/CMakeLists.txt" "cmake_minimum_required(VERSION 3.25)
project(game LANGUAGES CXX)
add_executable(dream_icon_cook IMPORTED)
set_target_properties(dream_icon_cook PROPERTIES IMPORTED_LOCATION \"${COOK}\")
add_subdirectory(engine)
add_executable(game game.cpp)
_dream_version_resource(game 1.2.3 \"Ñandú\")
_dream_icon_resource(game \"\${CMAKE_CURRENT_SOURCE_DIR}/icon.png\")
set_target_properties(game PROPERTIES RUNTIME_OUTPUT_DIRECTORY \"${dir}/bin\"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG \"${dir}/bin\")
")
run("${CMAKE_COMMAND}" -S "${dir}" -B "${dir}/build" -G "${GENERATOR}"
    "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}" "-DCMAKE_CXX_COMPILER=${COMPILER}"
    -DCMAKE_BUILD_TYPE=Debug)
run("${CMAKE_COMMAND}" --build "${dir}/build" --config Debug)
run("${CHECK}" exe "${dir}/bin/game.exe" 3366cc)
# "Ñandú", as Windows keeps it: two bytes for each letter.
file(READ "${dir}/bin/game.exe" program HEX)
if(NOT program MATCHES "d10061006e006400fa00")
    message(FATAL_ERROR "The program's details don't have the game's name")
endif()
file(COPY_FILE "${OUTPUT}/other.png" "${dir}/icon.png")
file(TOUCH "${dir}/icon.png")
run("${CMAKE_COMMAND}" --build "${dir}/build" --config Debug)
run("${CHECK}" exe "${dir}/bin/game.exe" cc6633)

message(STATUS "Icons are made, checked, and in a program")
