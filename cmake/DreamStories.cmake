# Compiles stories written in Ink, which the "ink" dialogue module plays (ADR 0196).

# In the cache, as a game whose build adds the engine as a subdirectory compiles them too.
set(DREAM_COMPILE_STORY_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/DreamCompileStory.cmake" CACHE INTERNAL
    "The script that compiles one story")

# Usage: dream_compile_stories(<target> <output folder> <folders...>)
#
# Compiles every .ink file in the folders into a .inkb file of the same name in the output folder, by
# the same path. Files whose names begin with _ are only for others to INCLUDE. Adds <target>, which
# makes them, if there are any, and keeps what it makes in the target's DREAM_STORIES property.
function(dream_compile_stories target output_dir)
    _dream_find_assets(sources relatives "*.ink" ${ARGN})
    if(NOT sources)
        return()
    endif()
    # vcpkg builds both for the build machine.
    foreach(tool IN ITEMS inklecate inkcpp_cl)
        set(port "${tool}")
        if(tool STREQUAL "inkcpp_cl")
            set(port inkcpp)
        endif()
        string(TOUPPER "DREAM_${tool}" variable)
        file(GLOB tool_dirs "${VCPKG_INSTALLED_DIR}/*/tools/${port}")
        find_program(${variable} ${tool} HINTS ${tool_dirs} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
        if(NOT ${variable})
            message(FATAL_ERROR "There are stories to compile, such as ${relatives}, but no ${tool}: "
                "the game's vcpkg.json must list \"${port}\" for the build machine, as the engine's "
                "does")
        endif()
    endforeach()

    set(outputs "")
    foreach(source relative IN ZIP_LISTS sources relatives)
        cmake_path(GET relative FILENAME name)
        if(name MATCHES "^_")
            continue()
        endif()
        set(output "${output_dir}/${relative}b")
        # Any of them may be included in any other.
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} "-DSTORY=${source}" "-DOUTPUT=${output}"
                "-DFOLDER=${CMAKE_CURRENT_BINARY_DIR}/${target}_work/${relative}"
                "-DINKLECATE=${DREAM_INKLECATE}" "-DINKCPP=${DREAM_INKCPP_CL}"
                -P "${DREAM_COMPILE_STORY_SCRIPT}"
            DEPENDS ${sources} "${DREAM_COMPILE_STORY_SCRIPT}" "${DREAM_INKLECATE}"
                "${DREAM_INKCPP_CL}"
            COMMENT "Compiling ${relative}"
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()
    add_custom_target(${target} DEPENDS ${outputs})
    set_target_properties(${target} PROPERTIES DREAM_STORIES "${outputs}")
endfunction()

# The stories among a game's assets, when it lists the "ink" dialogue module for this platform: they
# go to `output_dir`, and the game ships them in place of what the writer wrote. Sets <out_compiled>
# to whether it does.
function(_dream_cook_stories target output_dir config out_compiled)
    set(${out_compiled} OFF PARENT_SCOPE)
    cmake_path(ABSOLUTE_PATH config NORMALIZE)
    dream_read_module_config("${config}" "${DREAM_PLATFORM}" modules)
    if(NOT "ink" IN_LIST modules_BACKENDS_dialogue)
        return()
    endif()
    dream_compile_stories(${target}_stories "${output_dir}" ${ARGN})
    if(TARGET ${target}_stories)
        get_target_property(outputs ${target}_stories DREAM_STORIES)
        set_property(TARGET ${target} APPEND PROPERTY DREAM_GENERATED_ASSETS ${outputs})
    endif()
    set(${out_compiled} ON PARENT_SCOPE)
endfunction()
