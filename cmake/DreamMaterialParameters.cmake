# Writes where a game's material shader's parameters are, for one shader format (ADR 0143), run as
# `cmake -P` by _dream_compile_material_shaders. The compiler places them by each graphics API's
# rules, which differ, and says where, so games set them by name. The file, which the renderer reads:
#
#   size = 32                       # Bytes that all of them take.
#   [parameters.tip_color]
#   offset = 16                     # From the first parameter, in bytes.
#   components = 3                  # A float is 1, a float3 is 3.
#   default = [1.0, 0.9, 0.6]       # From [Default(...)], or zeros.
#
# Expects: SLANGC, SOURCE (the renderer's shader), MATERIAL (the game's file, for messages), OUTPUT,
# FORMAT and PROFILE (slangc's target and profile), OPTIONS (more for slangc, joined with |).

# A script has no project to set its policies, and before CMake 4 it would run with the oldest.
cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS SLANGC SOURCE MATERIAL OUTPUT FORMAT PROFILE OPTIONS)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "DreamMaterialParameters.cmake needs ${variable}.")
    endif()
endforeach()

string(REPLACE "|" ";" options "${OPTIONS}")
# The OpenGL formats go through SPIR-V, which places them.
if(FORMAT STREQUAL "glsl" OR FORMAT STREQUAL "essl")
    set(FORMAT spirv)
    set(PROFILE spirv_1_3)
endif()
if(FORMAT STREQUAL "spirv")
    list(APPEND options -DDREAM_SPIRV=1 -capability spvImageGatherExtended)
endif()
if(FORMAT STREQUAL "metal")
    set(profile "")
else()
    set(profile -profile ${PROFILE})
endif()

# HLSL rather than DXBC: placed the same, without running the whole DirectX compiler for it.
if(FORMAT STREQUAL "dxbc" OR FORMAT STREQUAL "dxil")
    set(FORMAT hlsl)
endif()
set(reflection "${OUTPUT}.json")
set(unused "${OUTPUT}.unused")
execute_process(
    COMMAND "${SLANGC}" "${SOURCE}" -target ${FORMAT} ${profile} -matrix-layout-column-major
        -warnings-disable 39001 ${options} -entry fragment_main -stage fragment
        -reflection-json "${reflection}" -o "${unused}"
    RESULT_VARIABLE result ERROR_VARIABLE errors)
file(REMOVE "${unused}")
if(NOT result EQUAL 0)
    file(REMOVE "${reflection}")
    message(FATAL_ERROR "slangc could not compile the material shader ${MATERIAL}:\n${errors}")
endif()
file(READ "${reflection}" json)
file(REMOVE "${reflection}")

# The block's second field, after its clock: the game's Parameters.
set(values "")
string(JSON count LENGTH "${json}" parameters)
math(EXPR last "${count} - 1")
foreach(i RANGE ${last})
    string(JSON name GET "${json}" parameters ${i} name)
    if(name STREQUAL "material_block")
        string(JSON values GET "${json}" parameters ${i} type elementType fields 1)
        break()
    endif()
endforeach()
if(values STREQUAL "")
    message(FATAL_ERROR "${MATERIAL} has no Parameters: a material shader starts with "
        "`struct Parameters {}` and then `#include \"dream/material.slang\"`.")
endif()

set(size 0)
set(text "")
string(JSON count ERROR_VARIABLE none LENGTH "${values}" type fields)
if(NOT none AND count GREATER 0)
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON field GET "${values}" type fields ${i})
        string(JSON name GET "${field}" name)
        if(name MATCHES "^(shader|moves|alpha_mode|double_sided)$")
            message(FATAL_ERROR "${MATERIAL}: a parameter can't be called '${name}', which means "
                "something else in a material file.")
        endif()
        string(JSON kind GET "${field}" type kind)
        set(components 0)
        if(kind STREQUAL "scalar")
            string(JSON scalar GET "${field}" type scalarType)
            set(components 1)
        elseif(kind STREQUAL "vector")
            string(JSON scalar GET "${field}" type elementType scalarType)
            string(JSON components GET "${field}" type elementCount)
        endif()
        if(components EQUAL 0 OR NOT scalar STREQUAL "float32")
            message(FATAL_ERROR "${MATERIAL}: the parameter '${name}' must be a float, float2, "
                "float3 or float4.")
        endif()
        string(JSON offset GET "${field}" binding offset)
        math(EXPR end "${offset} + 4 * ${components}")
        if(end GREATER size)
            set(size ${end})
        endif()

        set(defaults 0.0 0.0 0.0 0.0)
        string(JSON attributes ERROR_VARIABLE none LENGTH "${field}" userAttribs)
        if(NOT none AND attributes GREATER 0)
            math(EXPR last_attribute "${attributes} - 1")
            foreach(a RANGE ${last_attribute})
                string(JSON attribute GET "${field}" userAttribs ${a} name)
                if(attribute STREQUAL "Default")
                    set(defaults "")
                    foreach(c RANGE 3)
                        string(JSON value GET "${field}" userAttribs ${a} arguments ${c})
                        list(APPEND defaults ${value})
                    endforeach()
                endif()
            endforeach()
        endif()
        list(SUBLIST defaults 0 ${components} defaults)
        list(JOIN defaults ", " defaults)
        string(APPEND text "\n[parameters.${name}]\noffset = ${offset}\ncomponents = ${components}\n"
            "default = [${defaults}]\n")
    endforeach()
endif()
file(WRITE "${OUTPUT}" "size = ${size}\n${text}")
