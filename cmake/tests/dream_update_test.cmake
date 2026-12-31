# Checks `dream update` (ADR 0113): run with -DDREAM=<the tool> -DOUTPUT=<an empty folder to use>
# -DLINE=<the SDK's major.minor> -DSDK_MANIFEST=<the SDK's vcpkg.json>. Makes a project with
# `dream new`, which is up to date; then puts it behind the SDK as an older game would be, with an
# older find_package line, a library missing and an older baseline, and adds libraries and a license
# of the game's own; checks that --check finds that and changes nothing, that `update` brings it in
# step and keeps the game's own, and that a game asking for a newer line than the SDK's is refused.

if(NOT DREAM OR NOT OUTPUT OR NOT LINE OR NOT SDK_MANIFEST)
    message(FATAL_ERROR "Pass -DDREAM=<dream tool> -DOUTPUT=<folder> -DLINE=<x.y> "
                        "-DSDK_MANIFEST=<vcpkg.json>")
endif()
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")
set(game "${OUTPUT}/space_crates")

# Runs `dream` with `arguments`, and fails unless it exits with `expected` (0 or 1).
function(run_dream expected)
    execute_process(COMMAND "${DREAM}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(NOT result EQUAL expected)
        message(FATAL_ERROR "dream ${ARGN} exited with ${result}, not ${expected}:\n"
                            "${output}${errors}")
    endif()
    set(output "${output}${errors}" PARENT_SCOPE)
endfunction()

run_dream(0 new space_crates --path "${game}")
run_dream(0 update --path "${game}" --check)
if(NOT output MATCHES "is up to date")
    message(FATAL_ERROR "A new game isn't up to date:\n${output}")
endif()

# An older game: the line 0.0, without sdl3, at another baseline; with fmt and a license of its own.
file(READ "${game}/CMakeLists.txt" lists)
string(REGEX REPLACE "find_package\\(DreamEngine [0-9.]+" "find_package(DreamEngine 0.0"
    old_lists "${lists}")
file(WRITE "${game}/CMakeLists.txt" "${old_lists}")
file(READ "${game}/vcpkg.json" manifest)
string(JSON count LENGTH "${manifest}" dependencies)
math(EXPR last "${count} - 1")
foreach(index RANGE ${last})
    string(JSON type TYPE "${manifest}" dependencies ${index})
    if(type STREQUAL "STRING")
        string(JSON name GET "${manifest}" dependencies ${index})
        if(name STREQUAL "sdl3")
            string(JSON manifest REMOVE "${manifest}" dependencies ${index})
            break()
        endif()
    endif()
endforeach()
string(JSON manifest SET "${manifest}" builtin-baseline
    "\"0000000000000000000000000000000000000000\"")
string(JSON count LENGTH "${manifest}" dependencies)
string(JSON manifest SET "${manifest}" dependencies ${count} "\"fmt\"")
string(JSON manifest SET "${manifest}" license "\"LicenseRef-Proprietary\"")
file(WRITE "${game}/vcpkg.json" "${manifest}")

run_dream(1 update --path "${game}" --check)
if(NOT output MATCHES "find_package\\(DreamEngine ${LINE}\\), instead of 0\\.0" OR
        NOT output MATCHES "adding sdl3" OR NOT output MATCHES "Kept [^\n]*: fmt")
    message(FATAL_ERROR "--check didn't report the changes:\n${output}")
endif()
file(READ "${game}/vcpkg.json" after_check)
if(NOT after_check STREQUAL manifest)
    message(FATAL_ERROR "--check changed vcpkg.json")
endif()

run_dream(0 update --path "${game}")
file(READ "${game}/CMakeLists.txt" lists)
if(NOT lists MATCHES "find_package\\(DreamEngine ${LINE} REQUIRED\\)")
    message(FATAL_ERROR "find_package wasn't updated:\n${lists}")
endif()
file(READ "${game}/vcpkg.json" updated)
file(READ "${SDK_MANIFEST}" sdk)
string(JSON baseline GET "${updated}" builtin-baseline)
string(JSON sdk_baseline GET "${sdk}" builtin-baseline)
string(JSON name GET "${updated}" name)
string(JSON license GET "${updated}" license)
string(JSON version GET "${updated}" version-semver)
if(NOT baseline STREQUAL sdk_baseline OR NOT name STREQUAL "space-crates" OR
        NOT license STREQUAL "LicenseRef-Proprietary" OR NOT version STREQUAL "0.1.0" OR
        NOT updated MATCHES "\"sdl3\"" OR NOT updated MATCHES "\"fmt\"" OR
        updated MATCHES "doctest")
    message(FATAL_ERROR "vcpkg.json wasn't updated as it should be:\n${updated}")
endif()
run_dream(0 update --path "${game}" --check)
if(NOT output MATCHES "is up to date")
    message(FATAL_ERROR "An updated game isn't up to date:\n${output}")
endif()

# A game that asks for a newer line than the SDK's is left as it is.
string(REGEX REPLACE "find_package\\(DreamEngine [0-9.]+" "find_package(DreamEngine 99.0"
    newer "${lists}")
file(WRITE "${game}/CMakeLists.txt" "${newer}")
run_dream(1 update --path "${game}")
if(NOT output MATCHES "newer than this SDK")
    message(FATAL_ERROR "A newer line wasn't refused:\n${output}")
endif()

# Nor is one whose version is too large to be a number.
string(REGEX REPLACE "find_package\\(DreamEngine [0-9.]+"
    "find_package(DreamEngine 99999999999.0" impossible "${lists}")
file(WRITE "${game}/CMakeLists.txt" "${impossible}")
run_dream(1 update --path "${game}")
if(NOT output MATCHES "a DreamEngine version that can't be")
    message(FATAL_ERROR "An impossible version wasn't refused:\n${output}")
endif()
run_dream(1 update --path "${OUTPUT}/nothing")
