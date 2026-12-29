# Compiles one stage of a Slang shader to the Metal Shading Language for the metal backend (ADR
# 0090), run as `cmake -P` by _dream_compile_shaders.
#
# Slang gives each Metal resource the index of its DirectX register: register bn is buffer(n), tn
# texture(n) and sn sampler(n), which is the layout the metal backend binds. Storage buffers are the
# exception: a compute shader's register un, and a draw's tn, from t8 on, also become buffer(n), so
# the uniform block at b0 and the storage buffer at u0 would share buffer(0). This moves every
# storage buffer to buffer(16 + its slot), after checking each binding against the engine's layout,
# as the DirectX backends check theirs when loading a shader. A compute shader's group size, which
# Metal takes at dispatch rather than from the shader, goes in a first line the backend reads:
# `// dream-metal threads <x> <y> <z>`.
#
# Given METAL_SDK (macosx, iphoneos or iphonesimulator), the source is then compiled into a Metal
# library by Xcode's Metal compiler, which follows that line; METAL_OPTIONS holds the oldest
# platform version, such as -mios-version-min=16.3. Without it, the file is the source, which the
# backend compiles when loading it.
#
# Expects: SLANGC, SOURCE, STAGE (vertex, fragment or compute), OUTPUT; optional METAL_SDK and
# METAL_OPTIONS, and OPTIONS, more for slangc, joined with |.

foreach(variable IN ITEMS SLANGC SOURCE STAGE OUTPUT)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "DreamMetalShader.cmake needs ${variable}.")
    endif()
endforeach()

string(REPLACE "|" ";" options "${OPTIONS}")
set(raw "${OUTPUT}.raw")
set(reflection "${OUTPUT}.json")
execute_process(
    COMMAND "${SLANGC}" "${SOURCE}" -target metal -matrix-layout-column-major
        -warnings-disable 39001 ${options} -entry ${STAGE}_main -stage ${STAGE}
        -reflection-json "${reflection}" -o "${raw}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    file(REMOVE "${raw}" "${reflection}")
    message(FATAL_ERROR "slangc could not compile ${SOURCE} (${STAGE}) to Metal.")
endif()
file(READ "${raw}" msl)
file(READ "${reflection}" json)
file(REMOVE "${raw}" "${reflection}")

# The engine's layout (ADR 0013, 0027, 0036, 0064).
function(_dream_check_binding name kind index)
    set(where "${SOURCE} (${STAGE}): '${name}'")
    # Slang's Metal reflection gives every buffer, uniform or storage, as a Metal buffer index,
    # which is its register's number: un, or tn from t8 on, for a storage buffer.
    if(kind STREQUAL "constantBuffer" AND is_buffer)
        if(NOT (index LESS 4 OR (index GREATER_EQUAL 8 AND index LESS 12)))
            message(FATAL_ERROR "${where} is a storage buffer at register ${index}; storage "
                "buffers are written at u0 to u3 and read at t8 to t11, see ADR 0064.")
        endif()
    elseif(kind STREQUAL "constantBuffer")
        if(index GREATER 2)
            message(FATAL_ERROR "${where} is at register b${index}; the uniform block goes at b0, "
                "push constants at b1 and the per-draw block at b2, see ADR 0013 and 0036.")
        endif()
    elseif(kind STREQUAL "shaderResource")
        if(index GREATER 16 OR (index GREATER_EQUAL 12 AND is_buffer)
           OR (index GREATER_EQUAL 8 AND index LESS 12 AND NOT is_buffer))
            message(FATAL_ERROR "${where} is at register t${index}; textures go at t0 to t7 "
                "and t12 to t16, and storage buffers are read at t8 to t11, see ADR 0027, 0064 "
                "and 0163.")
        endif()
    elseif(kind STREQUAL "unorderedAccess")
        if(index GREATER_EQUAL 4)
            message(FATAL_ERROR "${where} is written at register u${index}; storage buffers are "
                "written at u0 to u3, see ADR 0064.")
        endif()
    elseif(kind STREQUAL "samplerState")
        if(index GREATER 12)
            message(FATAL_ERROR "${where} is at register s${index}; samplers go at s0 to s12, see "
                "ADR 0027.")
        endif()
    elseif(NOT kind STREQUAL "pushConstantBuffer" AND NOT kind STREQUAL "varyingInput"
           AND NOT kind STREQUAL "varyingOutput" AND NOT kind STREQUAL "uniform")
        message(FATAL_ERROR "${where} is of a kind the graphics interface doesn't offer (${kind}).")
    endif()
endfunction()

string(JSON parameter_count LENGTH "${json}" parameters)
if(parameter_count GREATER 0)
    math(EXPR last "${parameter_count} - 1")
    foreach(i RANGE ${last})
        string(JSON name GET "${json}" parameters ${i} name)
        string(JSON type_kind ERROR_VARIABLE no_type GET "${json}" parameters ${i} type kind)
        set(is_buffer FALSE)
        if(type_kind STREQUAL "resource")
            string(JSON shape ERROR_VARIABLE no_shape GET "${json}" parameters ${i} type baseShape)
            if(shape STREQUAL "structuredBuffer")
                set(is_buffer TRUE)
            endif()
        endif()
        # One binding, or a list of them for a parameter that takes several kinds of slot.
        set(bindings "")
        string(JSON binding ERROR_VARIABLE no_binding GET "${json}" parameters ${i} binding)
        if(no_binding)
            string(JSON count ERROR_VARIABLE no_list LENGTH "${json}" parameters ${i} bindings)
            if(NOT no_list AND count GREATER 0)
                math(EXPR last_binding "${count} - 1")
                foreach(j RANGE ${last_binding})
                    string(JSON one GET "${json}" parameters ${i} bindings ${j})
                    list(APPEND bindings "${one}")
                endforeach()
            endif()
        else()
            list(APPEND bindings "${binding}")
        endif()
        foreach(binding IN LISTS bindings)
            string(JSON kind GET "${binding}" kind)
            string(JSON index ERROR_VARIABLE no_index GET "${binding}" index)
            if(no_index)
                set(index 0)
            endif()
            # Vulkan's binding numbers, which Metal doesn't use.
            if(NOT kind STREQUAL "descriptorTableSlot")
                _dream_check_binding("${name}" "${kind}" "${index}")
            endif()
        endforeach()
    endforeach()
endif()

# Storage buffers, read or written, are the entry point's `device` pointers.
set(storage_base 16)
set(renumbered "")
set(rest "${msl}")
while(TRUE)
    string(REGEX MATCH "device\\* ([A-Za-z_0-9]+) \\[\\[buffer\\(([0-9]+)\\)\\]\\]" found "${rest}")
    if(NOT found)
        break()
    endif()
    set(variable "${CMAKE_MATCH_1}")
    set(index "${CMAKE_MATCH_2}")
    if(index GREATER_EQUAL 8)
        math(EXPR slot "${index} - 8")
    else()
        set(slot ${index})
    endif()
    math(EXPR moved "${storage_base} + ${slot}")
    string(FIND "${rest}" "${found}" at)
    string(LENGTH "${found}" found_length)
    string(SUBSTRING "${rest}" 0 ${at} before)
    math(EXPR after_start "${at} + ${found_length}")
    string(SUBSTRING "${rest}" ${after_start} -1 rest)
    string(APPEND renumbered "${before}device* ${variable} [[buffer(${moved})]]")
endwhile()
string(APPEND renumbered "${rest}")

set(header "")
if(STAGE STREQUAL "compute")
    string(JSON size ERROR_VARIABLE no_size GET "${json}" entryPoints 0 threadGroupSize)
    if(no_size)
        message(FATAL_ERROR "${SOURCE}: slangc reported no thread group size for the compute "
                            "stage.")
    endif()
    string(JSON x GET "${size}" 0)
    string(JSON y GET "${size}" 1)
    string(JSON z GET "${size}" 2)
    set(header "// dream-metal threads ${x} ${y} ${z}\n")
endif()

if(NOT METAL_SDK)
    file(WRITE "${OUTPUT}" "${header}${renumbered}")
    return()
endif()

# Compiled into a Metal library by Xcode's Metal compiler, so games needn't compile shaders when
# they start. A library is made for one platform, the one METAL_SDK names, and its oldest version.
# Fast math stays off, so that floating point matches the other backends'.
set(metal_source "${OUTPUT}.metal")
set(library "${OUTPUT}.metallib")
file(WRITE "${metal_source}" "${renumbered}")
execute_process(
    COMMAND xcrun -sdk ${METAL_SDK} metal ${METAL_OPTIONS} -fno-fast-math -w
        "${metal_source}" -o "${library}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    file(REMOVE "${library}")
    message(FATAL_ERROR "Metal's compiler could not compile ${SOURCE} (${STAGE}); its Metal "
                        "source is ${metal_source}.")
endif()
file(REMOVE "${metal_source}")
file(WRITE "${OUTPUT}.header" "${header}")
execute_process(COMMAND cat "${OUTPUT}.header" "${library}" OUTPUT_FILE "${OUTPUT}"
                RESULT_VARIABLE result)
file(REMOVE "${OUTPUT}.header" "${library}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not write ${OUTPUT}.")
endif()
