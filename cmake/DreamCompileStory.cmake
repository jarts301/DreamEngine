# Compiles one story written in Ink, for the build (ADR 0196). Run with cmake -P:
#
#   cmake -DSTORY=<story.ink> -DOUTPUT=<story.inkb> -DFOLDER=<folder to work in>
#         -DINKLECATE=<inklecate> -DINKCPP=<inkcpp_cl> -P DreamCompileStory.cmake
#
# inklecate, inkle's own compiler, checks it and says what is wrong in it, and inkcpp_cl makes what it
# wrote into the file the game reads. Both work on files of plain names in FOLDER, as inkcpp_cl can't
# open a path with letters that the system's own code page lacks.

# A script has no project to set its policies, and before CMake 4 it would run with the oldest.
cmake_minimum_required(VERSION 3.25)

foreach(needed IN ITEMS STORY OUTPUT FOLDER INKLECATE INKCPP)
    if(NOT DEFINED ${needed})
        message(FATAL_ERROR "DreamCompileStory.cmake needs ${needed}")
    endif()
endforeach()

file(REMOVE_RECURSE "${FOLDER}")
file(MAKE_DIRECTORY "${FOLDER}")
# It needs nothing of the system's languages, and Linux may lack the library it looks for them in.
set(ENV{DOTNET_SYSTEM_GLOBALIZATION_INVARIANT} 1)

# -c counts how often each part was seen, not only those the story asks about, so that a story which
# asks about one later still knows from an older save.
execute_process(
    COMMAND "${INKLECATE}" -c -o "${FOLDER}/story.json" "${STORY}"
    RESULT_VARIABLE result OUTPUT_VARIABLE said ERROR_VARIABLE said)
string(STRIP "${said}" said)
if(NOT result STREQUAL "0" OR NOT EXISTS "${FOLDER}/story.json")
    message(FATAL_ERROR "${STORY} doesn't compile (${result}):\n${said}")
endif()
# Warnings, and what the writer left to do.
if(said)
    message("${STORY}:\n${said}")
endif()

execute_process(
    COMMAND "${INKCPP}" -o story.inkb story.json
    WORKING_DIRECTORY "${FOLDER}"
    RESULT_VARIABLE result OUTPUT_VARIABLE said ERROR_VARIABLE said)
# It succeeds even when it reports an error.
if(NOT result STREQUAL "0" OR said MATCHES "ERROR" OR NOT EXISTS "${FOLDER}/story.inkb")
    message(FATAL_ERROR "${STORY} can't be made into a story file (${result}):\n${said}")
endif()
string(STRIP "${said}" said)
if(said)
    message("${STORY}:\n${said}")
endif()

cmake_path(GET OUTPUT PARENT_PATH output_folder)
file(MAKE_DIRECTORY "${output_folder}")
file(RENAME "${FOLDER}/story.inkb" "${OUTPUT}")
