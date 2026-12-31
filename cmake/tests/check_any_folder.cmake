# Copies a game to a folder whose name has Greek, Cyrillic and Japanese letters, and runs it there.
#
# Usage: cmake -DPROGRAM=<game> -DDIRECTORY=<folder to make it in> -P check_any_folder.cmake

cmake_path(GET PROGRAM PARENT_PATH source)
cmake_path(GET PROGRAM FILENAME name)
set(folder "${DIRECTORY}/Ωю ゲーム")
file(REMOVE_RECURSE "${DIRECTORY}")
file(MAKE_DIRECTORY "${folder}")
file(COPY "${source}/" DESTINATION "${folder}")
execute_process(COMMAND "${folder}/${name}" WORKING_DIRECTORY "${folder}" RESULT_VARIABLE result)
file(REMOVE_RECURSE "${DIRECTORY}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The game ended with ${result}")
endif()
