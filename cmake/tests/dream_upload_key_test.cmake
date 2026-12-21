# Checks `dream upload-key` (ADR 0136): run with -DDREAM=<the tool> -DOUTPUT=<a folder in the
# repository>. Makes a key in a folder of the system's for temporary files, checks its files open
# with the password they give and that nothing shows it, and that a folder that exists or is in a
# repository is refused. Without a JDK, only the refusals are checked.

if(NOT DREAM OR NOT OUTPUT)
    message(FATAL_ERROR "Pass -DDREAM=<dream tool> -DOUTPUT=<folder>")
endif()
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")

foreach(refused IN ITEMS "upload-key" "upload-key;--path" "upload-key;${OUTPUT}")
    execute_process(COMMAND "${DREAM}" ${refused} RESULT_VARIABLE result OUTPUT_QUIET ERROR_QUIET)
    if(result EQUAL 0)
        message(FATAL_ERROR "dream ${refused} should have failed")
    endif()
endforeach()
file(MAKE_DIRECTORY "${OUTPUT}/game/.git")
execute_process(COMMAND "${DREAM}" upload-key "${OUTPUT}/game/keys/mine"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE errors)
if(result EQUAL 0 OR NOT errors MATCHES "is in the repository" OR EXISTS "${OUTPUT}/game/keys")
    message(FATAL_ERROR "A key was made in a repository: ${errors}")
endif()

find_program(KEYTOOL keytool HINTS ENV JAVA_HOME PATH_SUFFIXES bin)
if(NOT KEYTOOL)
    message(STATUS "No JDK here: only the refusals were checked")
    return()
endif()

set(temporary "/tmp")
if(CMAKE_HOST_WIN32)
    file(TO_CMAKE_PATH "$ENV{TEMP}" temporary)
endif()
string(RANDOM LENGTH 12 suffix)
# A space, as in many users' folders, and a slash at the end, which mustn't matter.
set(folder "${temporary}/dream upload key ${suffix}")
execute_process(COMMAND "${DREAM}" upload-key "${folder}/"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
set(problem "")
if(NOT result EQUAL 0)
    set(problem "dream upload-key failed (${result}): ${errors}")
elseif(NOT EXISTS "${folder}/upload.p12" OR NOT EXISTS "${folder}/upload_certificate.pem")
    set(problem "The key's files are missing")
else()
    file(STRINGS "${folder}/signing.properties" line REGEX "^storePassword=")
    string(REPLACE "storePassword=" "" password "${line}")
    string(LENGTH "${password}" length)
    string(FIND "${output}${errors}" "${password}" shown)
    execute_process(COMMAND "${KEYTOOL}" -list -keystore "${folder}/upload.p12" -alias upload
            -storepass "${password}"
        RESULT_VARIABLE opened OUTPUT_QUIET ERROR_QUIET)
    if(length LESS 32)
        set(problem "The password is only ${length} letters")
    elseif(NOT shown EQUAL -1)
        set(problem "The password was printed")
    elseif(NOT opened EQUAL 0)
        set(problem "The key doesn't open with its password")
    endif()
endif()
file(REMOVE_RECURSE "${folder}")
if(NOT problem STREQUAL "")
    message(FATAL_ERROR "${problem}")
endif()
message(STATUS "dream upload-key made a key")
