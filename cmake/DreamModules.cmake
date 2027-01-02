# Declares interfaces and backends, and links the ones a project selects.
# See docs/adr/0006-module-system.md.

include(${CMAKE_CURRENT_LIST_DIR}/DreamModuleConfig.cmake)

if(ANDROID)
    set(dream_default_platform android)
elseif(IOS)
    set(dream_default_platform ios)
elseif(WIN32)
    set(dream_default_platform windows)
elseif(APPLE)
    set(dream_default_platform macos)
elseif(UNIX)
    set(dream_default_platform linux)
else()
    set(dream_default_platform "")
endif()
set(DREAM_PLATFORM "${dream_default_platform}" CACHE STRING
    "The [modules.<platform>] table used from project configurations")

# Usage: dream_add_interface(<name>)
function(dream_add_interface name)
    add_library(dream_interface_${name} INTERFACE)
    add_library(dream::interface_${name} ALIAS dream_interface_${name})
    target_include_directories(dream_interface_${name} INTERFACE include)
    target_link_libraries(dream_interface_${name} INTERFACE dream::core)
    target_compile_features(dream_interface_${name} INTERFACE cxx_std_20)
endfunction()

# Usage: dream_add_module(<interface> <backend> SOURCES <files...> [LIBRARIES <third-party...>]
#                         [SHADER_SUFFIX <suffix> SHADER_TARGET <target> SHADER_PROFILE <profile>]
#                         [NEWER_SHADER_SUFFIX <suffix> NEWER_SHADER_TARGET <target>
#                          NEWER_SHADER_PROFILE <profile>])
#
# The sources must define dream::modules::register_<interface>_<backend>, which the generated
# registration code calls.
#
# A graphics backend loads one compiled shader format, and declares it with the three SHADER_
# options: the suffix its Device::shader_file_suffix returns, and the slangc target and profile that
# produce that format. dream_add_game compiles a game's shaders once for every format that the
# game's selected backends load, so a project switches graphics backends by editing only its module
# lists. See docs/adr/0013-directx-and-shader-formats.md.
#
# A backend that draws with its own shaders, such as a renderer, lists their Slang files in SHADERS,
# and every game that links it compiles them with its own (ADR 0030).
#
# A renderer that takes games' material shaders lists the Slang files they are compiled through in
# MATERIAL_VERTEX_SHADERS and MATERIAL_FRAGMENT_SHADERS, by the stage each is compiled for. For each
# material shader of the game, the build compiles them with DREAM_MATERIAL defined and a folder on
# the include path that has dream_material_source.slang, which includes the game's file (ADR 0143).
#
# A backend that needs an Android permission, such as one that uses the network, lists it in
# ANDROID_PERMISSIONS, by its name after "android.permission.", such as INTERNET. A game's APK asks
# for the permissions of the backends it links, and no others (ADR 0043).
#
# A backend that calls an Android library from its Java code lists the library's Maven coordinates
# in ANDROID_DEPENDENCIES, such as com.android.billingclient:billing:7.1.1, and the game's APK is
# built with them. Beside its CMakeLists.txt, a backend may also have android/java, its Java code;
# android/res, its Android resources; android/manifest.xml, elements for the APK's <manifest>; and
# android/application.xml, elements for its <application> (ADR 0093).
#
# A graphics backend that can trace rays or draw with mesh shaders names what those shaders are
# compiled to in the NEWER_ options, with the suffix of its Device::newer_shader_file_suffix (ADR
# 0205). Without them they aren't compiled for it.
#
# On Macs and iPhones (ADR 0106), a backend lists the system frameworks it calls in
# APPLE_FRAMEWORKS, such as GameKit, linked only there, so its other platforms need no condition.
# Its .mm sources are Objective-C++, with automatic reference counting. Its .swift sources need
# enable_language(Swift) in its CMakeLists.txt, before dream_add_module; Swift is set to build for
# the game's platform and minimum version, and C++ calls it through functions marked @_cdecl.
# Beside its CMakeLists.txt, a backend may also have ios/info.plist and macos/info.plist, keys for
# the app's Info.plist, and ios/entitlements.plist and macos/entitlements.plist, its entitlements.
function(dream_add_module interface backend)
    set(lists SOURCES LIBRARIES SHADERS MATERIAL_VERTEX_SHADERS MATERIAL_FRAGMENT_SHADERS
        ANDROID_PERMISSIONS ANDROID_DEPENDENCIES APPLE_FRAMEWORKS)
    set(shader_options SHADER_SUFFIX SHADER_TARGET SHADER_PROFILE
        NEWER_SHADER_SUFFIX NEWER_SHADER_TARGET NEWER_SHADER_PROFILE)
    cmake_parse_arguments(PARSE_ARGV 2 ARG "" "${shader_options}" "${lists}")

    set(target dream_module_${interface}_${backend})
    add_library(${target} STATIC ${ARG_SOURCES})
    add_library(dream::module_${interface}_${backend} ALIAS ${target})
    target_link_libraries(${target}
        PUBLIC dream::core dream::interface_${interface}
        PRIVATE ${ARG_LIBRARIES})
    dream_configure_target(${target})

    # Objective-C++ and Swift, for the system frameworks of Macs and iPhones (ADR 0106).
    foreach(source IN LISTS ARG_SOURCES)
        if(source MATCHES "\\.mm$")
            if(NOT APPLE)
                message(FATAL_ERROR "dream_add_module(${interface} ${backend}): ${source} is "
                                    "Objective-C++, which only Macs and iPhones build. List it "
                                    "only if(APPLE).")
            endif()
            set_source_files_properties(${source} PROPERTIES LANGUAGE CXX
                COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc")
        elseif(source MATCHES "\\.swift$")
            get_property(languages GLOBAL PROPERTY ENABLED_LANGUAGES)
            if(NOT "Swift" IN_LIST languages)
                message(FATAL_ERROR "dream_add_module(${interface} ${backend}): ${source} is Swift: "
                                    "call enable_language(Swift) in its CMakeLists.txt first.")
            endif()
        endif()
    endforeach()
    if(APPLE)
        foreach(framework IN LISTS ARG_APPLE_FRAMEWORKS)
            target_link_libraries(${target} PRIVATE "-framework ${framework}")
        endforeach()
    endif()

    foreach(kind IN ITEMS SHADER NEWER_SHADER)
        if(ARG_${kind}_SUFFIX OR ARG_${kind}_TARGET OR ARG_${kind}_PROFILE)
            if(NOT (ARG_${kind}_SUFFIX AND ARG_${kind}_TARGET AND ARG_${kind}_PROFILE))
                message(FATAL_ERROR "dream_add_module(${interface} ${backend}) needs "
                                    "${kind}_SUFFIX, ${kind}_TARGET and ${kind}_PROFILE together.")
            endif()
            set_target_properties(${target} PROPERTIES DREAM_${kind}_FORMAT
                "${ARG_${kind}_SUFFIX}|${ARG_${kind}_TARGET}|${ARG_${kind}_PROFILE}")
        endif()
    endforeach()

    set(shaders "")
    foreach(shader IN LISTS ARG_SHADERS)
        cmake_path(ABSOLUTE_PATH shader BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        list(APPEND shaders "${shader}")
    endforeach()
    set_target_properties(${target} PROPERTIES DREAM_MODULE_SHADERS "${shaders}")
    # What the game's material shaders are compiled through (ADR 0143).
    foreach(stage IN ITEMS VERTEX FRAGMENT)
        set(shaders "")
        foreach(shader IN LISTS ARG_MATERIAL_${stage}_SHADERS)
            cmake_path(ABSOLUTE_PATH shader BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
            list(APPEND shaders "${shader}")
        endforeach()
        set_target_properties(${target} PROPERTIES
            DREAM_MODULE_MATERIAL_${stage}_SHADERS "${shaders}")
    endforeach()
    set_target_properties(${target} PROPERTIES
        DREAM_ANDROID_PERMISSIONS "${ARG_ANDROID_PERMISSIONS}"
        DREAM_ANDROID_DEPENDENCIES "${ARG_ANDROID_DEPENDENCIES}")
endfunction()

# The target triple Swift builds for, such as arm64-apple-ios16.3-simulator.
function(_dream_swift_target out_var)
    if(IOS)
        set(system ios)
    else()
        set(system macos)
    endif()
    set(triple "arm64-apple-${system}${CMAKE_OSX_DEPLOYMENT_TARGET}")
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        string(APPEND triple "-simulator")
    endif()
    set(${out_var} "${triple}" PARENT_SCOPE)
endfunction()

# Usage: dream_module_android_permissions(<target> <out-var>)
#
# Lists the Android permissions that the modules linked into <target> ask for, each once.
function(dream_module_android_permissions target out_var)
    _dream_module_list_property(${target} DREAM_ANDROID_PERMISSIONS permissions)
    set(${out_var} "${permissions}" PARENT_SCOPE)
endfunction()

# Usage: dream_module_android_dependencies(<target> <out-var>)
#
# Lists the Android libraries, as Maven coordinates, that the modules linked into <target> need,
# each once.
function(dream_module_android_dependencies target out_var)
    _dream_module_list_property(${target} DREAM_ANDROID_DEPENDENCIES dependencies)
    set(${out_var} "${dependencies}" PARENT_SCOPE)
endfunction()

# The values of a list property of every module linked into <target>, each once.
function(_dream_module_list_property target property out_var)
    get_target_property(module_targets ${target} DREAM_MODULE_TARGETS)
    set(values "")
    if(module_targets)
        foreach(module_target IN LISTS module_targets)
            get_target_property(asked ${module_target} ${property})
            if(asked)
                list(APPEND values ${asked})
            endif()
        endforeach()
        list(REMOVE_DUPLICATES values)
    endif()
    set(${out_var} "${values}" PARENT_SCOPE)
endfunction()

# Usage: dream_module_shader_formats(<target> <out-var>)
#
# Lists the shader formats that the modules linked into <target> by dream_link_modules load. Each
# entry is "<suffix>|<slangc target>|<slangc profile>", and each format appears once even when
# several backends share it. An entry that ends in "|newer" is for the shaders that trace rays and
# those of parts drawn in clusters alone, which the other entries leave out (ADR 0205).
function(dream_module_shader_formats target out_var)
    get_target_property(module_targets ${target} DREAM_MODULE_TARGETS)
    set(formats "")
    if(module_targets)
        foreach(module_target IN LISTS module_targets)
            get_target_property(format ${module_target} DREAM_SHADER_FORMAT)
            if(format)
                list(APPEND formats "${format}")
            endif()
            get_target_property(newer ${module_target} DREAM_NEWER_SHADER_FORMAT)
            if(newer)
                list(APPEND formats "${newer}|newer")
            endif()
        endforeach()
        list(REMOVE_DUPLICATES formats)
    endif()
    set(${out_var} "${formats}" PARENT_SCOPE)
endfunction()

# Usage: dream_link_modules(<target> CONFIG <toml-file> [MODULE_DIRS <folders...>])
#
# Builds the backends listed for the current platform, links them into <target>, and generates the
# code that registers them and embeds the configuration. Backends that aren't listed are not
# compiled at all. A backend is looked for in the game's MODULE_DIRS, laid out as the engine's
# `modules` folder, then in the engine's (ADR 0093).
function(dream_link_modules target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "CONFIG" "MODULE_DIRS")
    set(game_dirs "")
    foreach(dir IN LISTS ARG_MODULE_DIRS)
        cmake_path(ABSOLUTE_PATH dir BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        string(REGEX REPLACE "/$" "" dir "${dir}")
        if(NOT IS_DIRECTORY "${dir}")
            message(FATAL_ERROR "${target}'s module folder '${dir}' doesn't exist.")
        endif()
        list(APPEND game_dirs "${dir}")
    endforeach()
    if(NOT ARG_CONFIG)
        message(FATAL_ERROR "dream_link_modules(${target}) needs a CONFIG file.")
    endif()
    cmake_path(ABSOLUTE_PATH ARG_CONFIG NORMALIZE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ARG_CONFIG}")

    dream_read_module_config("${ARG_CONFIG}" "${DREAM_PLATFORM}" config)
    if(NOT config_FOUND)
        message(FATAL_ERROR "${ARG_CONFIG} has no [modules.${DREAM_PLATFORM}] table.")
    endif()

    # MSVC rejects string literals over about 16 KB, and the file is embedded as one.
    file(SIZE "${ARG_CONFIG}" config_size)
    if(config_size GREATER 16000)
        message(FATAL_ERROR "${ARG_CONFIG} is larger than the 16000 byte limit.")
    endif()

    # A module that enables Swift builds it for the game's platform and minimum version, as C++ is
    # (ADR 0106): swiftc otherwise targets the Mac it runs on.
    if(APPLE AND NOT CMAKE_Swift_COMPILER_TARGET)
        _dream_swift_target(CMAKE_Swift_COMPILER_TARGET)
    endif()

    set(DREAM_MODULE_DECLARATIONS "")
    set(DREAM_MODULE_CALLS "")
    set(module_targets "")
    set(module_libraries "")
    set(module_dirs "")

    foreach(interface IN LISTS config_INTERFACES)
        foreach(backend IN LISTS config_BACKENDS_${interface})
            set(module_target dream_module_${interface}_${backend})
            set(engine_modules "${DreamEngine_SOURCE_DIR}/modules")
            dream_find_module_dir(${interface} ${backend} "${engine_modules}" "${game_dirs}"
                module_dir "${ARG_CONFIG}")
            if(TARGET ${module_target})
                # Built for another game in the same build, which must have meant the same one.
                get_target_property(built_from ${module_target} SOURCE_DIR)
                cmake_path(NORMAL_PATH built_from)
                if(NOT built_from STREQUAL module_dir)
                    message(FATAL_ERROR "Two games in one build have different '${backend}' "
                                        "backends for '${interface}': ${built_from} and "
                                        "${module_dir}. Give one another name.")
                endif()
            elseif(module_dir STREQUAL "${engine_modules}/${interface}/${backend}")
                add_subdirectory("${module_dir}"
                    "${DreamEngine_BINARY_DIR}/modules/${interface}/${backend}")
            else()
                add_subdirectory("${module_dir}"
                    "${CMAKE_BINARY_DIR}/game_modules/${interface}/${backend}")
            endif()

            set(function_name "register_${interface}_${backend}")
            string(APPEND DREAM_MODULE_DECLARATIONS
                "[[nodiscard]] core::Result<void> ${function_name}(core::ModuleRegistry& registry);\n")
            string(APPEND DREAM_MODULE_CALLS
                "    if (Result<void> result = modules::${function_name}(registry); !result) {\n"
                "        return result;\n"
                "    }\n")
            list(APPEND module_targets dream_module_${interface}_${backend})
            list(APPEND module_libraries dream::module_${interface}_${backend})
            list(APPEND module_dirs "${module_dir}")
        endforeach()
    endforeach()
    # Other build steps, such as shader compilation and APK packaging, adapt to the selection.
    set_target_properties(${target} PROPERTIES
        DREAM_MODULE_TARGETS "${module_targets}"
        DREAM_MODULE_DIRS "${module_dirs}")

    file(READ "${ARG_CONFIG}" DREAM_MODULE_CONFIG_TEXT)
    set(DREAM_MODULE_CONFIG_PATH "${ARG_CONFIG}")

    set(generated "${CMAKE_CURRENT_BINARY_DIR}/${target}_module_registration.cpp")
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/module_registration.cpp.in" "${generated}"
        @ONLY)
    target_sources(${target} PRIVATE "${generated}")
    target_link_libraries(${target} PRIVATE dream::core ${module_libraries})
endfunction()
