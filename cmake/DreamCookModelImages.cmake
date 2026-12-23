# Cooks the images inside one .glb, as Blender exports them, for the build (ADR 0144). Run with
# cmake -P:
#
#   cmake -DMODEL=<model.glb> -DOUTPUT=<cooked.glb> -DFOLDER=<folder for the images>
#         -DMODEL_COOK=<dream_model_cook> -DKTX=<ktx>
#         -DCOLOR=<argument>|... -DNORMAL=<argument>|... -DLINEAR=<argument>|...
#         [-DTIMEOUT=<seconds>] -P DreamCookModelImages.cmake
#
# The model cook tool takes the images out, `ktx create` cooks each with the arguments the project's
# texture cooker gives for its use, and the tool writes the model with the cooked ones in their
# place. A model without images is copied. The cooked images stay in FOLDER, named by their bytes,
# so exporting a model again cooks only the images that changed.

# A script has no project to set its policies, and before CMake 4 it would run with the oldest.
cmake_minimum_required(VERSION 3.25)

foreach(needed IN ITEMS MODEL OUTPUT FOLDER MODEL_COOK KTX COLOR NORMAL LINEAR)
    if(NOT DEFINED ${needed})
        message(FATAL_ERROR "DreamCookModelImages.cmake needs ${needed}")
    endif()
endforeach()
if(NOT DEFINED TIMEOUT)
    set(TIMEOUT 300)
endif()
cmake_path(GET MODEL FILENAME model_name)

function(_dream_run_model_cook)
    execute_process(COMMAND "${MODEL_COOK}" ${ARGN} RESULT_VARIABLE result)
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "Cooking the images in ${model_name} failed: ${result}")
    endif()
endfunction()

# Images cooked with other arguments are cooked again.
set(arguments "${KTX}\n${COLOR}\n${NORMAL}\n${LINEAR}\n")
set(stamp "${FOLDER}/arguments.txt")
set(cooked_with "")
if(EXISTS "${stamp}")
    file(READ "${stamp}" cooked_with)
endif()
if(NOT cooked_with STREQUAL arguments)
    file(REMOVE_RECURSE "${FOLDER}")
    file(WRITE "${stamp}" "${arguments}")
endif()

_dream_run_model_cook(images "${MODEL}" "${FOLDER}")
file(STRINGS "${FOLDER}/images.txt" images)
foreach(image IN LISTS images)
    set(cooked "${FOLDER}/${image}.ktx2")
    if(EXISTS "${cooked}")
        continue()
    endif()
    string(REGEX REPLACE "-.*$" "" use "${image}")
    string(TOUPPER "${use}" use)
    # Under another name until it is whole, so a build stopped halfway leaves nothing to trust.
    set(unfinished "${FOLDER}/${image}.unfinished")
    execute_process(
        COMMAND ${CMAKE_COMMAND}
            "-DCOOK=${KTX}|create|${${use}}|${FOLDER}/${image}.png|${unfinished}"
            "-DOUTPUT=${unfinished}" "-DTIMEOUT=${TIMEOUT}"
            -P "${CMAKE_CURRENT_LIST_DIR}/DreamCookTexture.cmake"
        RESULT_VARIABLE result)
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "Cooking the images in ${model_name} failed")
    endif()
    file(RENAME "${unfinished}" "${cooked}")
    file(REMOVE "${FOLDER}/${image}.png")
endforeach()
_dream_run_model_cook(pack "${MODEL}" "${FOLDER}" "${OUTPUT}")

# Images the model no longer has.
file(GLOB cooked_images RELATIVE "${FOLDER}" "${FOLDER}/*.ktx2")
foreach(cooked IN LISTS cooked_images)
    string(REGEX REPLACE "\\.ktx2$" "" image "${cooked}")
    if(NOT image IN_LIST images)
        file(REMOVE "${FOLDER}/${cooked}")
    endif()
endforeach()
