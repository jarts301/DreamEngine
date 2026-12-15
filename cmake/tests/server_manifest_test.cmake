# The vcpkg.json that dedicated servers build with (tools/server, ADR 0117) must name the engine's
# vcpkg baseline, so a server is built with the same library versions as its game, and only
# libraries the engine's own vcpkg.json lists, so nothing is added there alone.
# Usage: cmake -DSOURCE=<engine folder> -P server_manifest_test.cmake
file(READ "${SOURCE}/vcpkg.json" engine)
file(READ "${SOURCE}/tools/server/vcpkg.json" server)

string(JSON engine_baseline GET "${engine}" builtin-baseline)
string(JSON server_baseline GET "${server}" builtin-baseline)
if(NOT engine_baseline STREQUAL server_baseline)
    message(FATAL_ERROR "tools/server/vcpkg.json's builtin-baseline is ${server_baseline}, but the "
                        "engine's is ${engine_baseline}: change both together")
endif()

# A dependency is a name, or an object with one.
function(_dependency_names manifest out)
    set(names "")
    string(JSON count LENGTH "${manifest}" dependencies)
    math(EXPR last "${count} - 1")
    foreach(index RANGE ${last})
        string(JSON type TYPE "${manifest}" dependencies ${index})
        if(type STREQUAL "OBJECT")
            string(JSON name GET "${manifest}" dependencies ${index} name)
        else()
            string(JSON name GET "${manifest}" dependencies ${index})
        endif()
        list(APPEND names "${name}")
    endforeach()
    set(${out} "${names}" PARENT_SCOPE)
endfunction()

_dependency_names("${engine}" engine_names)
_dependency_names("${server}" server_names)
foreach(name IN LISTS server_names)
    if(NOT name IN_LIST engine_names)
        message(FATAL_ERROR "tools/server/vcpkg.json lists ${name}, which the engine's vcpkg.json "
                            "doesn't")
    endif()
endforeach()
message(STATUS "The servers' vcpkg.json keeps to the engine's")
