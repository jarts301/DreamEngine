# The other vcpkg.json files, which dedicated servers (tools/server, ADR 0117) and the builds with
# sanitizers (tools/sanitize, ADR 0142) use, must name the engine's vcpkg baseline, so each is built
# with the same library versions as the engine, and only libraries the engine's own vcpkg.json
# lists, so nothing is added there alone.
# Usage: cmake -DSOURCE=<engine folder> -P server_manifest_test.cmake
cmake_minimum_required(VERSION 3.25)

file(READ "${SOURCE}/vcpkg.json" engine)
string(JSON engine_baseline GET "${engine}" builtin-baseline)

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
foreach(file IN ITEMS tools/server/vcpkg.json tools/sanitize/vcpkg.json)
    file(READ "${SOURCE}/${file}" manifest)
    string(JSON baseline GET "${manifest}" builtin-baseline)
    if(NOT engine_baseline STREQUAL baseline)
        message(FATAL_ERROR "${file}'s builtin-baseline is ${baseline}, but the engine's is "
                            "${engine_baseline}: change them together")
    endif()
    _dependency_names("${manifest}" names)
    foreach(name IN LISTS names)
        if(NOT name IN_LIST engine_names)
            message(FATAL_ERROR "${file} lists ${name}, which the engine's vcpkg.json doesn't")
        endif()
    endforeach()
endforeach()
message(STATUS "The other vcpkg.json files keep to the engine's")
