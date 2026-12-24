# Leaves the samples' GPU checks out of a build that has no GPU to run them on (ADR 0153).
#
# Usage: dream_leave_out_gpu_checks(<directory>)
#
# With DREAM_BUILD_GPU_CHECKS off, as in CI for a pull request, building everything skips each
# program under <directory> named for the graphics backend it checks, dream_<sample>_<backend>_check.
# They are still configured, so a mistake in their lists of modules or files is found, and each can
# still be built by its name. One that CTest runs is never left out.
function(dream_leave_out_gpu_checks directory)
    get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(tests DIRECTORY "${directory}" PROPERTY TESTS)
    foreach(target IN LISTS targets)
        if(target MATCHES "_(vulkan|metal|directx|directx12|opengl|opengles)_check$" AND
           NOT target IN_LIST tests)
            set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL ON)
        endif()
    endforeach()
    get_property(subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(subdirectory IN LISTS subdirectories)
        dream_leave_out_gpu_checks("${subdirectory}")
    endforeach()
endfunction()
