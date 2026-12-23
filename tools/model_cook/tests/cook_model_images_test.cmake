# Checks DreamCookModelImages.cmake (ADR 0144), which cooks the images inside a model, with the real
# tools, on the samples' brick wall as Blender 5.1 exports it with JPEG images. Run with:
#
#   cmake -DOUTPUT=<folder> -DMODEL_COOK=<dream_model_cook> -DKTX=<ktx> -DCONFIG=<dream.toml>
#         -P cook_model_images_test.cmake

# A script has no project to set its policies, and before CMake 4 it would run with the oldest.
cmake_minimum_required(VERSION 3.25)

set(root "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(wall "${CMAKE_CURRENT_LIST_DIR}/brick_wall_blender.glb")
file(REMOVE_RECURSE "${OUTPUT}")

include("${root}/cmake/cookers/textures/ktx2_uastc.cmake")
foreach(use IN ITEMS color normal linear)
    cmake_language(CALL dream_texture_cooker_ktx2_uastc ${use} arguments)
    list(JOIN arguments "|" ${use}_arguments)
endforeach()

# Cooks `model` into `output` with `ktx`, and sets out_result.
function(cook model output ktx color out_result)
    execute_process(
        COMMAND ${CMAKE_COMMAND} "-DMODEL=${model}" "-DOUTPUT=${output}" "-DFOLDER=${OUTPUT}/images"
            "-DMODEL_COOK=${MODEL_COOK}" "-DKTX=${ktx}" "-DCOLOR=${color}"
            "-DNORMAL=${normal_arguments}" "-DLINEAR=${linear_arguments}" -DTIMEOUT=60
            -P "${root}/cmake/DreamCookModelImages.cmake"
        RESULT_VARIABLE result OUTPUT_VARIABLE log ERROR_VARIABLE log)
    set(${out_result} "${result}" PARENT_SCOPE)
    set(log "${log}" PARENT_SCOPE)
endfunction()

# How many times `text` is in a file's strings.
function(count file text out)
    file(STRINGS "${file}" lines REGEX "${text}")
    string(REGEX MATCHALL "${text}" found "${lines}")
    list(LENGTH found length)
    set(${out} "${length}" PARENT_SCOPE)
endfunction()

# Each image is cooked as its material uses it, and replaces its source.
set(cooked "${OUTPUT}/wall.glb")
cook("${wall}" "${cooked}" "${KTX}" "${color_arguments}" result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The wall wasn't cooked: ${result}\n${log}")
endif()
count("${wall}" "image/jpeg" jpegs)
count("${cooked}" "image/ktx2" ktx2s)
count("${cooked}" "image/jpeg" left)
if(NOT jpegs EQUAL 3 OR NOT ktx2s EQUAL 3 OR NOT left EQUAL 0)
    message(FATAL_ERROR "${ktx2s} of the wall's ${jpegs} images were cooked, and ${left} left")
endif()
foreach(use IN ITEMS color normal linear)
    file(GLOB images "${OUTPUT}/images/${use}-*.ktx2")
    list(LENGTH images length)
    if(NOT length EQUAL 1)
        message(FATAL_ERROR "The wall has one ${use} image, but these were cooked: ${images}")
    endif()
    set(${use}_image "${images}")
endforeach()
file(GLOB sources "${OUTPUT}/images/*.png" "${OUTPUT}/images/*.unfinished")
if(sources)
    message(FATAL_ERROR "Cooking left these behind: ${sources}")
endif()

# The result is a model the cook tool, which reads models as the runtime does, takes.
execute_process(COMMAND "${MODEL_COOK}" "${cooked}" "${OUTPUT}/wall.lods" "${CONFIG}" windows
        "${OUTPUT}/wall.clips" "${OUTPUT}"
    RESULT_VARIABLE result ERROR_VARIABLE log)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The cooked wall can't be read: ${log}")
endif()

# Images that didn't change aren't cooked again: only the one missing here is, which a cooker that
# can't cook shows.
file(SHA256 "${cooked}" first)
cook("${wall}" "${OUTPUT}/again.glb" "${KTX}" "${color_arguments}" result)
file(SHA256 "${OUTPUT}/again.glb" again)
if(NOT result EQUAL 0 OR NOT first STREQUAL again)
    message(FATAL_ERROR "Cooking the wall again gave something else: ${result}\n${log}")
endif()
file(TIMESTAMP "${normal_image}" before "%s")
file(REMOVE "${color_image}")
execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 1.1)
cook("${wall}" "${OUTPUT}/again.glb" "${KTX}" "${color_arguments}" result)
file(TIMESTAMP "${normal_image}" after "%s")
if(NOT result EQUAL 0 OR NOT EXISTS "${color_image}" OR NOT before EQUAL after)
    message(FATAL_ERROR "Only the missing image should have been cooked: ${result}\n${log}")
endif()

# Other arguments cook them again.
string(REPLACE "--uastc-quality|2" "--uastc-quality|0" faster "${color_arguments}")
cook("${wall}" "${OUTPUT}/again.glb" "${KTX}" "${faster}" result)
file(TIMESTAMP "${normal_image}" after "%s")
if(NOT result EQUAL 0 OR before EQUAL after)
    message(FATAL_ERROR "Other arguments didn't cook the images again: ${result}\n${log}")
endif()

# A model without images inside is copied as it is, and its folder keeps no images of others.
set(crate "${root}/samples/assets/models/crate.glb")
cook("${crate}" "${OUTPUT}/crate.glb" "${KTX}" "${faster}" result)
file(SHA256 "${crate}" source)
file(SHA256 "${OUTPUT}/crate.glb" copy)
file(GLOB images "${OUTPUT}/images/*.ktx2")
if(NOT result EQUAL 0 OR NOT source STREQUAL copy OR images)
    message(FATAL_ERROR "A model without images: ${result}, ${images}\n${log}")
endif()

# A cooker that fails, and a file that isn't a model, fail the build, naming the model.
cook("${wall}" "${OUTPUT}/fails.glb" "${KTX}" "--no-such-argument" result)
if(result EQUAL 0 OR NOT log MATCHES "brick_wall_blender" OR EXISTS "${OUTPUT}/fails.glb")
    message(FATAL_ERROR "A cook that fails: ${result}\n${log}")
endif()
cook("${CMAKE_CURRENT_LIST_FILE}" "${OUTPUT}/fails.glb" "${KTX}" "${faster}" result)
if(result EQUAL 0 OR NOT log MATCHES "not a valid" OR EXISTS "${OUTPUT}/fails.glb")
    message(FATAL_ERROR "A file that isn't a model: ${result}\n${log}")
endif()
