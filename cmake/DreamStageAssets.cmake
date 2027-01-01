# Merges a game's asset folders into one, as the game will see them. Run with cmake -P:
#
#   cmake -DSOURCES=<dir>|<dir>... -DDESTINATION=<dir> [-DCOOKED=ON]
#         [-DCOOKED_MODELS=ON] [-DLEAVE_OUT=<folder>|...] [-DCOMPILED_STORIES=ON]
#         -P DreamStageAssets.cmake
#
# Later folders win when two have the same file. With COOKED, PNG files in a folder named
# "textures" are left out, since the build cooked each into a .ktx2 that one of the folders holds.
# See docs/adr/0024-texture-cooking.md. PNG files under a LEAVE_OUT folder, relative to the assets'
# root, are left out too: the build packed them into an atlas (ADR 0052). With COOKED_MODELS, .glb
# files come only from the last folder, where the build wrote each with its images cooked (ADR
# 0144). With COMPILED_STORIES, .ink files are left out: the build made each into a .inkb (ADR 0196).
#
# What the destination has that no folder does any more, such as an asset that was deleted or
# renamed, is removed, or the game would go on finding it here and ship it. The asset database,
# which the next step writes there (ADR 0047), stays.

# A script has no project to set its policies, and before CMake 4 it would run with the oldest.
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCES OR NOT DEFINED DESTINATION)
    message(FATAL_ERROR "DreamStageAssets.cmake needs SOURCES and DESTINATION")
endif()

string(REPLACE "|" ";" source_dirs "${SOURCES}")
string(REPLACE "|" ";" leave_out "${LEAVE_OUT}")
list(GET source_dirs -1 last_dir)

# What is left out, as expressions for paths relative to an asset folder: one of the folders above a
# project may be called "textures" too.
set(png "[^/]+\\.[Pp][Nn][Gg]$")
set(left_out "")
if(COOKED)
    list(APPEND left_out "^([^/]+/)*textures/([^/]+/)*${png}")
endif()
if(COMPILED_STORIES)
    list(APPEND left_out "\\.ink$")
endif()
foreach(folder IN LISTS leave_out)
    # As a plain name.
    string(REGEX REPLACE "([][+.*()^$?|\\])" "\\\\\\1" folder "${folder}")
    list(APPEND left_out "^${folder}/([^/]+/)*${png}")
endforeach()

# The files in a folder, relative to it. In a search, brackets in the folder's own path would mean
# one of the letters inside.
function(_dream_list_files folder out)
    string(REPLACE "[" "[[]" pattern "${folder}")
    file(GLOB_RECURSE files ${ARGN} LIST_DIRECTORIES false RELATIVE "${folder}" "${pattern}/*")
    set(${out} "${files}" PARENT_SCOPE)
endfunction()

# What each folder gives, from the last to the first: a file that a later one has isn't the earlier
# one's to give. Copying both in turn would leave whichever came first, when their dates are within
# a second, as after a git clone: file(COPY) takes such files for the same.
list(LENGTH source_dirs folder_count)
set(wanted "")
foreach(index RANGE ${folder_count} 1 -1)
    math(EXPR position "${index} - 1")
    list(GET source_dirs ${position} source_dir)
    _dream_list_files("${source_dir}" files FOLLOW_SYMLINKS)
    foreach(pattern IN LISTS left_out)
        list(FILTER files EXCLUDE REGEX "${pattern}")
    endforeach()
    if(COOKED_MODELS AND NOT source_dir STREQUAL last_dir)
        list(FILTER files EXCLUDE REGEX "\\.glb$")
    endif()
    if(files AND wanted)
        list(REMOVE_ITEM files ${wanted})
    endif()
    set(files_${index} "${files}")
    list(APPEND wanted ${files})
endforeach()

# Before copying: where the system takes "Crate.png" and "crate.png" for one file, a file whose name
# changed only so is copied under its new name.
file(MAKE_DIRECTORY "${DESTINATION}")
_dream_list_files("${DESTINATION}" stale)
list(REMOVE_ITEM stale "asset_database.toml" ${wanted})
foreach(file IN LISTS stale)
    file(REMOVE "${DESTINATION}/${file}")
    # And the folders that leaves empty.
    cmake_path(GET file PARENT_PATH folder)
    while(NOT folder STREQUAL "")
        string(REPLACE "[" "[[]" pattern "${DESTINATION}/${folder}")
        file(GLOB left LIST_DIRECTORIES true "${pattern}/*")
        if(left)
            break()
        endif()
        file(REMOVE_RECURSE "${DESTINATION}/${folder}")
        cmake_path(GET folder PARENT_PATH folder)
    endwhile()
endforeach()

# Files beside each other go together. Those already there, with the same date, stay as they are, so
# hot reload doesn't see a change that isn't one.
foreach(index RANGE 1 ${folder_count})
    math(EXPR position "${index} - 1")
    list(GET source_dirs ${position} source_dir)
    set(together "")
    set(folder "")
    foreach(file IN LISTS files_${index})
        cmake_path(GET file PARENT_PATH file_folder)
        if(together AND NOT file_folder STREQUAL folder)
            file(COPY ${together} DESTINATION "${DESTINATION}/${folder}")
            set(together "")
        endif()
        set(folder "${file_folder}")
        list(APPEND together "${source_dir}/${file}")
    endforeach()
    if(together)
        file(COPY ${together} DESTINATION "${DESTINATION}/${folder}")
    endif()
endforeach()
