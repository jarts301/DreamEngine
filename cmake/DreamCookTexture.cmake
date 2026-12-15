# Runs one texture cook, `ktx create`, for the build. Run with cmake -P:
#
#   cmake -DCOOK=<ktx>|create|<argument>|...|<source>|<output> -DOUTPUT=<output>
#         [-DTIMEOUT=<seconds>] [-DATTEMPTS=<count>] -P DreamCookTexture.cmake
#
# Makes the output's folder, then runs COOK, its arguments joined with |. A cook that runs past
# TIMEOUT seconds is stopped and run again, up to ATTEMPTS times in all, and then fails the build
# step, naming the texture, rather than leave the build waiting forever. A cook that fails is not
# run again: its error is the input's or the cooker's. TIMEOUT 0 waits for as long as it takes.
#
# ktx 4.4.2's encoder could hang forever, with no CPU use, as it finished an image; the ktx overlay
# port in cmake/ports fixes that. The timeout stays for any other hang. See
# docs/adr/0116-texture-cook-hang.md.

if(NOT DEFINED COOK OR NOT DEFINED OUTPUT)
    message(FATAL_ERROR "DreamCookTexture.cmake needs COOK and OUTPUT")
endif()
if(NOT DEFINED TIMEOUT)
    set(TIMEOUT 300)
endif()
if(NOT DEFINED ATTEMPTS)
    set(ATTEMPTS 3)
endif()

string(REPLACE "|" ";" command "${COOK}")
cmake_path(GET OUTPUT PARENT_PATH output_dir)
file(MAKE_DIRECTORY "${output_dir}")
set(timeout_arguments "")
if(TIMEOUT GREATER 0)
    set(timeout_arguments TIMEOUT ${TIMEOUT})
endif()

foreach(attempt RANGE 1 ${ATTEMPTS})
    execute_process(COMMAND ${command} ${timeout_arguments} RESULT_VARIABLE result)
    if(result STREQUAL "0")
        return()
    endif()
    # What a stopped cook left is not a texture.
    file(REMOVE "${OUTPUT}")
    if(NOT result MATCHES "timeout")
        message(FATAL_ERROR "Cooking ${OUTPUT} failed: ${result}")
    endif()
    if(attempt LESS ATTEMPTS)
        message(WARNING "Cooking ${OUTPUT} took more than ${TIMEOUT} s, so it was stopped and "
                        "runs again (attempt ${attempt} of ${ATTEMPTS})")
    endif()
endforeach()
message(FATAL_ERROR "Cooking ${OUTPUT} took more than ${TIMEOUT} s in each of ${ATTEMPTS} "
                    "attempts. Raise DREAM_TEXTURE_COOK_TIMEOUT if a texture this large needs more")
