# Checks DreamCookTexture.cmake, which runs one texture cook for the build (ADR 0116), with cmake
# commands in place of ktx: a cook that finishes, one that fails, and one that hangs. Run with:
#
#   cmake -DOUTPUT=<folder> -P cook_texture_test.cmake

get_filename_component(script "${CMAKE_CURRENT_LIST_DIR}/../DreamCookTexture.cmake" ABSOLUTE)
file(REMOVE_RECURSE "${OUTPUT}")

# Runs the script with `cook`, its arguments joined with |, and sets out_result and out_log.
function(cook command output timeout out_result out_log)
    execute_process(
        COMMAND ${CMAKE_COMMAND} "-DCOOK=${command}" "-DOUTPUT=${output}" "-DTIMEOUT=${timeout}"
            -DATTEMPTS=2 -P "${script}"
        RESULT_VARIABLE result OUTPUT_VARIABLE log ERROR_VARIABLE log)
    # CMake wraps long messages, so a line break counts as a space.
    string(REGEX REPLACE "[ \r\n]+" " " log "${log}")
    set(${out_result} "${result}" PARENT_SCOPE)
    set(${out_log} "${log}" PARENT_SCOPE)
endfunction()

# A cook that finishes: its folder is made first, and the texture is kept.
set(texture "${OUTPUT}/finishes/textures/crate.ktx2")
cook("${CMAKE_COMMAND}|-E|touch|${texture}" "${texture}" 60 result log)
if(NOT result EQUAL 0 OR NOT EXISTS "${texture}")
    message(FATAL_ERROR "A cook that finishes: result ${result}\n${log}")
endif()

# A cook that fails is not run again, and its texture is removed.
set(texture "${OUTPUT}/fails/crate.ktx2")
file(MAKE_DIRECTORY "${OUTPUT}/fails")
file(TOUCH "${texture}")
cook("${CMAKE_COMMAND}|-E|false" "${texture}" 60 result log)
if(result EQUAL 0 OR NOT log MATCHES "Cooking .*crate\\.ktx2 failed" OR log MATCHES "runs again"
   OR EXISTS "${texture}")
    message(FATAL_ERROR "A cook that fails: result ${result}\n${log}")
endif()

# A cook that hangs is stopped at the timeout, run again, and then fails, naming the texture.
set(texture "${OUTPUT}/hangs/crate.ktx2")
string(TIMESTAMP start "%s")
cook("${CMAKE_COMMAND}|-E|sleep|60" "${texture}" 1 result log)
string(TIMESTAMP end "%s")
math(EXPR seconds "${end} - ${start}")
if(result EQUAL 0 OR NOT log MATCHES "attempt 1 of 2"
   OR NOT log MATCHES "crate\\.ktx2 took more than 1 s in each of 2 attempts" OR seconds GREATER 30)
    message(FATAL_ERROR "A cook that hangs: result ${result} after ${seconds} s\n${log}")
endif()
