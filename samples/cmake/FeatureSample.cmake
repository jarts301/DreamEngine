# Builds a feature sample and its checks from one test configuration (samples/README.md).
#
# Usage: dream_add_feature_sample(<name> SOURCES <files...> [ASSETS <directories...>]
#                                 [SHADERS <slang-files...>] [MATERIAL_SHADERS <slang-files...>]
#                                 APPLICATION_ID <id> DISPLAY_NAME <text>
#                                 NULL_PASS <regex> [FRAMES <n>] [WARP]
#                                 [NEWER_VIEWS <view>|<settings>...]
#                                 [VIEWS <view>|<variable>=<value>...])
#
# Makes dream_<name>, the game itself from dream.toml, and its checks from tests/check.toml.in:
#
# - dream_<name>_<backend>_check for vulkan, on Macs metal, and on Windows directx, directx12,
#   opengl and opengles: frame FRAMES (60 by default) on the real GPU, compared with
#   tests/reference/screenshots/<name>.png. Not CTests, because build servers have no GPU.
# - dream_<name>_null, a CTest with no display or GPU, passing when its output matches NULL_PASS.
# - With WARP, dream_<name>_warp_check, a CTest comparing the picture on Windows' software
#   rasterizer, so build servers without a GPU compare it too (ADR 0021).
# - For each of NEWER_VIEWS, dream_<name>_<view>_vulkan_check, and _directx12_check on Windows: that
#   backend's check with those settings in the place of @VIEW@, compared with <name>_<view>.png. For
#   what only these backends do, such as rays, or only shows from some places.
# - For each of VIEWS, dream_<name>_<view>_<backend>_check for every backend above: the same check
#   with another value for a variable of the template's own, compared with <name>_<view>.png.
#
# tests/check.toml.in is a whole configuration in which @RHI@ is the graphics backend, @RHI_TABLE@
# its settings, @SCREENSHOT@ the [screenshot] table (empty for the null check), @QUIT_AFTER@ the
# frames it runs and @VIEW@ a view's settings (empty for the others). Every target can include the samples' shared headers, in samples/common.
set(DREAM_SAMPLES_COMMON_DIR "${CMAKE_CURRENT_LIST_DIR}/../common")

function(dream_add_feature_sample name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "WARP" "APPLICATION_ID;DISPLAY_NAME;NULL_PASS;FRAMES"
        "SOURCES;ASSETS;SHADERS;MATERIAL_SHADERS;NEWER_VIEWS;VIEWS")
    if(NOT ARG_FRAMES)
        set(ARG_FRAMES 60)
    endif()
    dream_add_game(dream_${name} SOURCES ${ARG_SOURCES} CONFIG dream.toml ASSETS ${ARG_ASSETS}
        SHADERS ${ARG_SHADERS} MATERIAL_SHADERS ${ARG_MATERIAL_SHADERS}
        APPLICATION_ID ${ARG_APPLICATION_ID}
        DISPLAY_NAME "${ARG_DISPLAY_NAME}")
    target_include_directories(dream_${name} PRIVATE "${DREAM_SAMPLES_COMMON_DIR}")
    if(NOT DREAM_BUILD_TESTS)
        return()
    endif()

    set(template "${CMAKE_CURRENT_SOURCE_DIR}/tests/check.toml.in")
    set(config_dir "${CMAKE_CURRENT_BINARY_DIR}/check_configs")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${template}")

    # backend, the rhi module, its settings, and whether the picture is checked.
    set(checks "vulkan|vulkan|[rhi.vulkan]\nvalidation = true")
    # Metal has no validation setting: MTL_DEBUG_LAYER=1 in the environment turns it on (ADR 0090).
    if(APPLE)
        list(APPEND checks "metal|metal|")
    endif()
    if(WIN32)
        list(APPEND checks
            "directx|directx|[rhi.directx]\ndebug = true"
            "directx12|directx12|[rhi.directx12]\ndebug = true"
            "opengl|opengl|[rhi.opengl]\ndebug = true"
            "opengles|opengles|[rhi.opengles]\ndebug = true")
        if(ARG_WARP AND NOT CMAKE_CROSSCOMPILING)
            list(APPEND checks "warp|directx|[rhi.directx]\nsoftware = true\ndebug = false")
        endif()
    endif()
    list(APPEND checks "null|null|")
    foreach(view IN LISTS ARG_NEWER_VIEWS)
        string(REPLACE "|" ";" parts "${view}")
        list(GET parts 0 view_name)
        list(GET parts 1 view_settings)
        list(APPEND checks "${view_name}_vulkan|vulkan|[rhi.vulkan]\nvalidation = true|${view_settings}")
        if(WIN32)
            list(APPEND checks
                "${view_name}_directx12|directx12|[rhi.directx12]\ndebug = true|${view_settings}")
        endif()
    endforeach()
    # The same for each graphics backend, after the rest, as they set variables of the template.
    set(graphics_checks ${checks})
    list(FILTER graphics_checks INCLUDE REGEX "^(vulkan|metal|directx|directx12|opengl|opengles)[|]")
    foreach(view IN LISTS ARG_VIEWS)
        string(REPLACE "|" ";" parts "${view}")
        list(GET parts 0 view_name)
        list(GET parts 1 view_variable)
        foreach(check IN LISTS graphics_checks)
            list(APPEND checks "${view_name}_${check}||${view_name}|${view_variable}")
        endforeach()
    endforeach()

    foreach(check IN LISTS checks)
        string(REPLACE "|" ";" parts "${check}")
        list(GET parts 0 backend)
        list(GET parts 1 RHI)
        list(LENGTH parts count)
        set(RHI_TABLE "")
        if(count GREATER 2)
            list(GET parts 2 RHI_TABLE)
            string(REPLACE "\\n" "\n" RHI_TABLE "${RHI_TABLE}")
        endif()
        set(VIEW "")
        set(picture ${name})
        if(count GREATER 3)
            list(GET parts 3 VIEW)
            string(REGEX REPLACE "_(vulkan|directx12)$" "" picture "${name}_${backend}")
        endif()
        if(count GREATER 5)
            list(GET parts 4 view_name)
            set(picture "${name}_${view_name}")
            list(GET parts 5 view_variable)
            string(REPLACE "=" ";" view_variable "${view_variable}")
            list(GET view_variable 0 variable)
            set(usual_value "${${variable}}")
            list(GET view_variable 1 ${variable})
        endif()
        if(backend STREQUAL "null")
            set(SCREENSHOT "")
            set(QUIT_AFTER 5)
            set(target dream_${name}_null)
        else()
            # The warp check ends at the compared frame, so CTest gets its result.
            if(backend STREQUAL "warp")
                set(quit true)
            else()
                set(quit false)
            endif()
            set(SCREENSHOT "# Compares a frame with the reference image, within a tolerance. See docs/adr/0021.
[screenshot]
frame = ${ARG_FRAMES}
save = \"${name}_${backend}_screenshot.png\"
reference = \"assets:/screenshots/${picture}.png\"
tolerance = 24
max_differing = 0.01
quit = ${quit}")
            math(EXPR QUIT_AFTER "${ARG_FRAMES} + 60")
            set(target dream_${name}_${backend}_check)
        endif()
        configure_file("${template}" "${config_dir}/${backend}.toml" @ONLY)
        if(count GREATER 5)
            # For the views after this one.
            set(${variable} "${usual_value}")
        endif()
        dream_add_game(${target} SOURCES ${ARG_SOURCES} CONFIG "${config_dir}/${backend}.toml"
            ASSETS ${ARG_ASSETS} tests/reference SHADERS ${ARG_SHADERS}
            MATERIAL_SHADERS ${ARG_MATERIAL_SHADERS})
        target_include_directories(${target} PRIVATE "${DREAM_SAMPLES_COMMON_DIR}")
    endforeach()

    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_${name}_null COMMAND dream_${name}_null)
        set_tests_properties(dream_${name}_null PROPERTIES
            PASS_REGULAR_EXPRESSION "${ARG_NULL_PASS}"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        if(TARGET dream_${name}_warp_check)
            add_test(NAME dream_${name}_warp_check COMMAND dream_${name}_warp_check)
            set_tests_properties(dream_${name}_warp_check PROPERTIES
                PASS_REGULAR_EXPRESSION "Screenshot matches")
        endif()
    endif()
endfunction()
