# Builds a game for the current platform. See docs/adr/0007-platform-and-game-loop.md.
#
# Usage: dream_add_game(<name> SOURCES <files...> CONFIG <toml-file> [ASSETS <directories...>]
#                       [SHADERS <slang-files...>] [MATERIAL_SHADERS <slang-files...>]
#                       [APPLICATION_ID <id> DISPLAY_NAME <text>]
#                       [VERSION <major.minor.patch>] [ICON <png>] [MODULE_DIRS <folders...>]
#                       [SERVER])
#
# SERVER also builds the game's dedicated server, <name>_server (ADR 0117), on Windows, macOS and
# Linux: the same sources with the modules in CONFIG's [modules.server] table, such as the
# headless platform and null graphics, and the values in its [server] table put over the rest.
# Its textures aren't cooked, since a server never draws them. <name>_server_package is the server
# ready to hand out: a folder with the program and assets.pak. With DREAM_SERVERS_ONLY on, as in
# the linux-server preset, a build makes the servers of the games that have one, and nothing else.
#
# MODULE_DIRS are the game's own module folders, laid out as the engine's `modules` folder:
# <folder>/<interface>/<backend>/CMakeLists.txt. The backends that CONFIG lists are looked for in
# them, in order, then in the engine's (ADR 0093). This is where a game keeps the modules it
# writes itself, such as those that call a store's SDK.
#
# The game's version (ADR 0048) is VERSION, or else the calling project's, as in
# project(my_game VERSION 1.4.2). A release build sets DREAM_GAME_VERSION from its tag, which wins
# over both. The game knows it as runtime::game_version(), its crash reports carry it, and so do its
# program's file properties on Windows and its APK's or bundle's versionName and versionCode.
#
# ICON is the game's icon, one square PNG of at least 1024x1024 for every platform, with its subject
# inside the middle two thirds, as phones cut the corners off. The build makes each size from it:
# for Windows, in the program itself; for Android, an adaptive icon (ADR 0138); and for the .app of
# Macs and iPhones (ADR 0086, 0088). Without it the game has the
# engine's, cmake/icons/dream_engine.png; a dedicated server's program has none.
#
# The shaders of the modules the game links, such as its renderer's, are compiled with its own.
#
# Each shader file must define vertex_main and fragment_main. They become the game assets
# assets:/shaders/<file>.vert and .frag, plus the suffix given by rhi::Device::shader_file_suffix.
# They are compiled once for each format that the game's graphics backends load, so the module
# lists in CONFIG decide the formats; see dream_add_module.
#
# MATERIAL_SHADERS are the game's own looks for its models' materials (ADR 0143), each a file such as
# shaders/leaves.slang that a model's material file names as "leaves". They are compiled through the
# shaders of the game's renderer module, for each format too. See docs/guides/material-shaders.md.
#
# On PC this creates an executable, with the assets copied next to it, and a <name>_package target:
# a folder with the program and assets.pak, or on macOS an .app. On Android it creates libmain.so
# and, if APPLICATION_ID is given and ANDROID_HOME is set, a <name>_apk target.

include(${CMAKE_CURRENT_LIST_DIR}/DreamCookConfig.cmake)

# The engine's settings menu (ADR 0101), for a game's ASSETS: its document, font and text, as
# assets:/dream/... files, which runtime::SettingsMenu reads. In the cache, as a game whose build
# adds the engine as a subdirectory, as find_package(DreamEngine) does, sees no plain variable.
get_filename_component(_dream_settings_menu_assets
    "${CMAKE_CURRENT_LIST_DIR}/../runtime/assets/settings_menu" ABSOLUTE)
set(DREAM_SETTINGS_MENU_ASSETS "${_dream_settings_menu_assets}" CACHE INTERNAL
    "The engine's settings menu, for a game's ASSETS")

# The engine's icon, for games that name none (ADR 0138). In the cache for the same reason.
set(DREAM_DEFAULT_ICON "${CMAKE_CURRENT_LIST_DIR}/icons/dream_engine.png" CACHE INTERNAL
    "The icon of games that name none")

# The version of every game in this build, from a release's tag, such as 1.4.2 for v1.4.2. Empty
# for each game's own.
set(DREAM_GAME_VERSION "" CACHE STRING "Every game's version, as a release sets it from its tag")

# Folders of texture cookers (ADR 0043), searched in order: the engine's own, then any a project
# adds, for a cooker of its own named in its [cook] table.
set(DREAM_TEXTURE_COOKER_DIRS "${CMAKE_CURRENT_LIST_DIR}/cookers/textures" CACHE STRING
    "Folders of texture cookers, searched in order")

# How long one texture cook may run before it is stopped and run again, three times in all, so a
# cook that hangs fails its build step instead of leaving the build waiting forever (ADR 0116).
# 0 waits for as long as it takes.
set(DREAM_TEXTURE_COOK_TIMEOUT 300 CACHE STRING
    "Seconds one texture cook may run before it is stopped and run again, or 0 for no limit")
# In the cache, as a game whose build adds the engine as a subdirectory runs the cooks.
set(DREAM_COOK_TEXTURE_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/DreamCookTexture.cmake" CACHE INTERNAL
    "The script that runs one texture cook")

function(dream_add_game name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "SERVER;_SERVER_BUILD"
        "CONFIG;APPLICATION_ID;DISPLAY_NAME;VERSION;ICON"
        "SOURCES;SHADERS;MATERIAL_SHADERS;ASSETS;MODULE_DIRS")
    # The dedicated server (ADR 0117), from the same sources, on desktops only.
    if(ARG_SERVER AND NOT ANDROID AND NOT IOS)
        set(server_arguments SOURCES ${ARG_SOURCES} CONFIG "${ARG_CONFIG}" _SERVER_BUILD)
        foreach(list_option IN ITEMS SHADERS MATERIAL_SHADERS ASSETS MODULE_DIRS)
            if(ARG_${list_option})
                list(APPEND server_arguments ${list_option} ${ARG_${list_option}})
            endif()
        endforeach()
        if(ARG_VERSION)
            list(APPEND server_arguments VERSION "${ARG_VERSION}")
        endif()
        if(ARG_DISPLAY_NAME)
            list(APPEND server_arguments DISPLAY_NAME "${ARG_DISPLAY_NAME} server")
        endif()
        dream_add_game(${name}_server ${server_arguments})
    endif()
    if(DREAM_SERVERS_ONLY AND NOT ARG__SERVER_BUILD)
        return()
    endif()
    if(ARG__SERVER_BUILD)
        # For this function and those it calls: the [modules.server] table, and no cooked
        # textures.
        set(DREAM_PLATFORM server)
        set(DREAM_COOK_TEXTURES OFF)
        set(server_build ON)
    else()
        set(server_build OFF)
    endif()
    # An empty folder would mean the project's own, with its build folder.
    foreach(asset_dir IN LISTS ARG_ASSETS)
        if(asset_dir STREQUAL "")
            message(FATAL_ERROR "${name} has an empty folder in its ASSETS, which usually means a "
                                "variable there is misspelled or not set")
        endif()
    endforeach()
    _dream_game_version(${name} "${ARG_VERSION}" version version_code)
    set(icon "")
    if(ARG_ICON)
        cmake_path(ABSOLUTE_PATH ARG_ICON NORMALIZE OUTPUT_VARIABLE icon)
        _dream_check_icon(${name} "${icon}")
    elseif(NOT server_build)
        set(icon "${DREAM_DEFAULT_ICON}")
    endif()

    if(ANDROID)
        set(native_dir "${CMAKE_CURRENT_BINARY_DIR}/${name}_native")
        add_library(${name} SHARED ${ARG_SOURCES})
        set_target_properties(${name} PROPERTIES
            OUTPUT_NAME main
            LIBRARY_OUTPUT_DIRECTORY "${native_dir}/${ANDROID_ABI}")
    else()
        add_executable(${name} ${ARG_SOURCES})
        # Each game gets its own folder, because its assets are copied next to it: games sharing a
        # folder would copy into the same assets folder at once, and fail at random.
        set_target_properties(${name} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${name}")
    endif()

    target_sources(${name} PRIVATE "${DreamEngine_SOURCE_DIR}/runtime/entry/game_entry.cpp")
    target_link_libraries(${name} PRIVATE dream::runtime)
    dream_configure_target(${name})
    target_compile_definitions(${name} PRIVATE "DREAM_GAME_VERSION=\"${version}\"")
    set_target_properties(${name} PROPERTIES
        DREAM_GAME_VERSION "${version}"
        DREAM_GAME_VERSION_CODE "${version_code}")
    if(WIN32)
        _dream_version_resource(${name} "${version}" "${ARG_DISPLAY_NAME}")
        if(icon)
            _dream_icon_resource(${name} "${icon}")
        endif()
    endif()
    dream_link_modules(${name} CONFIG "${ARG_CONFIG}" MODULE_DIRS ${ARG_MODULE_DIRS})

    # On iOS, a game that runs on SDL's platform module starts through SDL, which starts UIKit
    # (ADR 0088); one on the null platform alone, such as a scripted check, runs directly.
    get_target_property(module_targets ${name} DREAM_MODULE_TARGETS)
    if(IOS AND "dream_module_platform_sdl3" IN_LIST module_targets)
        target_compile_definitions(${name} PRIVATE DREAM_START_THROUGH_SDL)
    endif()

    set(material_vertex "")
    set(material_fragment "")
    # A game that lists a profiler counts its heap allocations, which costs a little on every one,
    # so games that don't list one are left alone. See docs/adr/0016-profiling-resources.md.
    foreach(module_target IN LISTS module_targets)
        get_target_property(module_shaders ${module_target} DREAM_MODULE_SHADERS)
        if(module_shaders)
            list(APPEND ARG_SHADERS ${module_shaders})
        endif()
        foreach(stage IN ITEMS vertex fragment)
            string(TOUPPER ${stage} upper_stage)
            get_target_property(module_shaders ${module_target}
                DREAM_MODULE_MATERIAL_${upper_stage}_SHADERS)
            if(module_shaders)
                list(APPEND material_${stage} ${module_shaders})
            endif()
        endforeach()
    endforeach()
    # Modules built from the same files, such as forward and forward_plus (ADR 0037), share their
    # shaders, compiled once.
    list(REMOVE_DUPLICATES ARG_SHADERS)
    list(REMOVE_DUPLICATES material_vertex)
    list(REMOVE_DUPLICATES material_fragment)
    list(FILTER module_targets INCLUDE REGEX "^dream_module_profiler_")
    if(module_targets)
        target_sources(${name} PRIVATE "${DreamEngine_SOURCE_DIR}/runtime/entry/heap_counting.cpp")
    endif()

    # Each directory's contents are merged into the game's assets, and what the build makes from
    # them, compiled shaders and cooked textures, comes last.
    set(asset_dirs "")
    foreach(asset_dir IN LISTS ARG_ASSETS)
        cmake_path(ABSOLUTE_PATH asset_dir NORMALIZE)
        list(APPEND asset_dirs "${asset_dir}")
    endforeach()
    set(generated_assets "${CMAKE_CURRENT_BINARY_DIR}/${name}_generated_assets")
    set(shader_dirs "")
    if(ARG_SHADERS)
        dream_module_shader_formats(${name} shader_formats)
        if(shader_formats)
            _dream_compile_shaders(${name} shader_set_dir "${shader_formats}" ${ARG_SHADERS})
            list(APPEND shader_dirs "${shader_set_dir}")
        else()
            message(STATUS "${name} has shaders, but none of its modules loads compiled shaders, "
                           "so they are not compiled.")
        endif()
    endif()
    # The game's material shaders, compiled through its renderer's (ADR 0143). A server, or a game
    # whose renderer takes none, compiles nothing, but its models may still name them.
    set(material_names "")
    set(material_sources "")
    foreach(material IN LISTS ARG_MATERIAL_SHADERS)
        cmake_path(ABSOLUTE_PATH material NORMALIZE)
        cmake_path(GET material STEM material_name)
        if(NOT EXISTS "${material}")
            message(FATAL_ERROR "${name} lists the material shader ${material}, which isn't there")
        endif()
        if(NOT material_name MATCHES "^[A-Za-z0-9_-]+$")
            message(FATAL_ERROR "${name}'s material shader ${material} needs a name of letters, "
                "digits, _ and -, which its models' material files call it by")
        endif()
        if(material_name IN_LIST material_names)
            message(FATAL_ERROR "${name} has two material shaders called ${material_name}")
        endif()
        list(APPEND material_names "${material_name}")
        list(APPEND material_sources "${material}")
    endforeach()
    if(material_sources)
        dream_module_shader_formats(${name} shader_formats)
        list(FILTER shader_formats EXCLUDE REGEX "\\|newer$")
        if(shader_formats AND material_vertex AND material_fragment)
            _dream_compile_material_shaders(${name} material_dir "${shader_formats}"
                "${material_vertex}" "${material_fragment}" ${material_sources})
            list(APPEND shader_dirs "${material_dir}")
        else()
            message(STATUS "${name} has material shaders, but its modules don't draw them, so they "
                           "are not compiled.")
        endif()
    endif()
    list(JOIN material_names "|" material_names)
    set(textures_cooked OFF)
    if(DREAM_COOK_TEXTURES)
        _dream_cook_textures(${name} "${generated_assets}" "${ARG_CONFIG}" textures_cooked
            ${asset_dirs})
    endif()
    _dream_cook_model_images(${name} "${generated_assets}" "${ARG_CONFIG}" models_cooked
        ${asset_dirs})
    if(DREAM_COOK_MODELS)
        _dream_cook_models(${name} "${generated_assets}" "${ARG_CONFIG}" ${models_cooked}
            ${asset_dirs})
    endif()
    _dream_cook_atlases(${name} "${generated_assets}" "${ARG_CONFIG}" packed_folders ${asset_dirs})
    _dream_cook_stories(${name} "${generated_assets}" "${ARG_CONFIG}" stories_compiled
        ${asset_dirs})
    _dream_remove_stale_assets(${name} "${generated_assets}")
    list(APPEND asset_dirs ${shader_dirs} "${generated_assets}")

    # A target of its own that runs on every build, so a changed asset is copied even when the
    # program itself is up to date. On PC it fills the assets folder next to the program, naming
    # the program's folder directly, since naming the program would make each target wait for the
    # other. On Android the APK packages the staged folder.
    if(ANDROID)
        set(staged_dir "${CMAKE_CURRENT_BINARY_DIR}/${name}_staged_assets")
    else()
        set(staged_dir "${CMAKE_CURRENT_BINARY_DIR}/${name}")
        get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
        if(multi_config)
            string(APPEND staged_dir "/$<CONFIG>")
        endif()
        string(APPEND staged_dir "/assets")
    endif()
    list(JOIN asset_dirs "|" joined_dirs)
    list(JOIN packed_folders "|" packed_folders)
    # After staging, the asset database: what each file is and needs, and its bundle (ADR 0047).
    # A file that names one the assets don't have fails the build here.
    dream_read_cook_config("${ARG_CONFIG}" "${DREAM_PLATFORM}" texture_cooker)
    if(NOT textures_cooked)
        set(texture_cooker none)
    endif()
    dream_read_bundle_config("${ARG_CONFIG}" bundles)
    # A packaged game reads its bundles from archives of their own, which only the bundles source
    # knows: the game must read through it.
    if(bundles)
        cmake_path(ABSOLUTE_PATH ARG_CONFIG NORMALIZE OUTPUT_VARIABLE config_path)
        dream_read_module_config("${config_path}" "${DREAM_PLATFORM}" modules)
        set(first_source "")
        if(modules_BACKENDS_asset_source)
            list(GET modules_BACKENDS_asset_source 0 first_source)
        endif()
        if(NOT first_source STREQUAL "bundles")
            message(FATAL_ERROR "${config_path} names bundles, which a game reads through the "
                "\"bundles\" asset source: list it first in [modules.${DREAM_PLATFORM}], as "
                "asset_source = [\"bundles\"].")
        endif()
    endif()
    # Joined with |, as a ; in a command's argument would split it.
    list(JOIN bundles "|" bundles)
    add_custom_target(${name}_assets
        COMMAND ${CMAKE_COMMAND} "-DSOURCES=${joined_dirs}" "-DDESTINATION=${staged_dir}"
            "-DCOOKED=${textures_cooked}" "-DCOOKED_MODELS=${models_cooked}"
            "-DLEAVE_OUT=${packed_folders}" "-DCOMPILED_STORIES=${stories_compiled}"
            -P "${DreamEngine_SOURCE_DIR}/cmake/DreamStageAssets.cmake"
        COMMAND ${CMAKE_COMMAND} "-DASSETS=${staged_dir}" "-DPLATFORM=${DREAM_PLATFORM}"
            "-DTEXTURE_COOKER=${texture_cooker}" "-DBUNDLES=${bundles}"
            "-DMATERIAL_SHADERS=${material_names}"
            -P "${DreamEngine_SOURCE_DIR}/cmake/DreamAssetDatabase.cmake"
        VERBATIM)
    foreach(made IN ITEMS shaders material_shaders textures model_images models atlases stories)
        if(TARGET ${name}_${made})
            add_dependencies(${name}_assets ${name}_${made})
        endif()
    endforeach()

    if(ANDROID)
        if(ARG_APPLICATION_ID)
            _dream_add_apk(${name} "${native_dir}" "${staged_dir}" "${ARG_APPLICATION_ID}"
                "${ARG_DISPLAY_NAME}" "${icon}")
            if(TARGET ${name}_apk)
                add_dependencies(${name}_apk ${name}_assets)
                add_dependencies(${name}_aab ${name}_assets)
                add_dependencies(${name}_release ${name}_assets)
            endif()
        endif()
    else()
        add_dependencies(${name} ${name}_assets)

        # The game ready to hand out: the program, and its assets packed into assets.pak, which it
        # reads in place of the assets folder. See docs/adr/0024-texture-cooking.md. On macOS, an
        # .app with them inside (ADR 0085), and on iOS, an .app and an .ipa (ADR 0088).
        if(IOS)
            cmake_path(ABSOLUTE_PATH ARG_CONFIG NORMALIZE OUTPUT_VARIABLE config_path)
            _dream_read_orientation("${config_path}" orientation)
            _dream_add_ios_package(${name} "${staged_dir}" "${ARG_APPLICATION_ID}"
                "${ARG_DISPLAY_NAME}" "${icon}" "${orientation}")
        elseif(TARGET dream_pack AND APPLE AND NOT server_build)
            _dream_add_mac_package(${name} "${staged_dir}" "${ARG_APPLICATION_ID}"
                "${ARG_DISPLAY_NAME}" "${icon}")
        elseif(TARGET dream_pack)
            set(package_dir "${CMAKE_CURRENT_BINARY_DIR}/${name}_package")
            add_custom_target(${name}_package
                COMMAND ${CMAKE_COMMAND} -E rm -rf "${package_dir}"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${package_dir}"
                COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${name}>" "${package_dir}"
                COMMAND dream_pack "${staged_dir}" "${package_dir}/assets.pak"
                COMMENT "Packaging ${name} in ${package_dir}"
                VERBATIM)
            add_dependencies(${name}_package ${name} dream_pack)

            # The release (ADR 0048): the package zipped, and the program's symbols apart.
            get_target_property(version ${name} DREAM_GAME_VERSION)
            set(symbols "")
            if(MSVC AND DREAM_RELEASE_SYMBOLS)
                set(symbols "$<TARGET_PDB_FILE:${name}>")
            endif()
            add_custom_target(${name}_release
                COMMAND ${CMAKE_COMMAND} "-DNAME=${name}" "-DVERSION=${version}"
                    "-DPLATFORM=${DREAM_PLATFORM}"
                    "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/${name}_release"
                    "-DPACKAGE=${package_dir}" "-DSYMBOLS=${symbols}"
                    -P "${DreamEngine_SOURCE_DIR}/cmake/DreamRelease.cmake"
                VERBATIM)
            add_dependencies(${name}_release ${name}_package)
        endif()
    endif()
endfunction()

# The Info.plist and entitlements fragments of the modules linked into <name>, from each one's
# <system>/info.plist and <system>/entitlements.plist, where <system> is ios or macos (ADR 0106),
# and the privacy manifest fragments: the engine's, then each module's apple/privacy.plist and
# <system>/privacy.plist (ADR 0109). Joined with "|", as a list's ";" would split a custom
# command's argument.
function(_dream_apple_module_fragments name system info_var entitlements_var privacy_var)
    get_target_property(module_dirs ${name} DREAM_MODULE_DIRS)
    set(info "")
    set(entitlements "")
    set(privacy "${DreamEngine_SOURCE_DIR}/cmake/apple/privacy.plist")
    foreach(module_dir IN LISTS module_dirs)
        if(EXISTS "${module_dir}/${system}/info.plist")
            list(APPEND info "${module_dir}/${system}/info.plist")
        endif()
        if(EXISTS "${module_dir}/${system}/entitlements.plist")
            list(APPEND entitlements "${module_dir}/${system}/entitlements.plist")
        endif()
        foreach(folder IN ITEMS apple ${system})
            if(EXISTS "${module_dir}/${folder}/privacy.plist")
                list(APPEND privacy "${module_dir}/${folder}/privacy.plist")
            endif()
        endforeach()
    endforeach()
    list(JOIN info "|" info)
    list(JOIN entitlements "|" entitlements)
    list(JOIN privacy "|" privacy)
    set(${info_var} "${info}" PARENT_SCOPE)
    set(${entitlements_var} "${entitlements}" PARENT_SCOPE)
    set(${privacy_var} "${privacy}" PARENT_SCOPE)
endfunction()

# <name>_package, the game's .app in <name>_package/<display name>.app, and <name>_release, which
# zips it, and its symbols apart (ADR 0048, 0085). A game that draws with Vulkan carries the Vulkan
# loader and MoltenVK from the Vulkan SDK.
function(_dream_add_mac_package name staged_dir application_id display_name icon)
    if(display_name STREQUAL "")
        set(display_name "${name}")
    endif()
    if(application_id STREQUAL "")
        set(application_id "org.dreamengine.${name}")
    endif()
    get_target_property(version ${name} DREAM_GAME_VERSION)

    set(vulkan_arguments "")
    get_target_property(module_targets ${name} DREAM_MODULE_TARGETS)
    if("dream_module_rhi_vulkan" IN_LIST module_targets)
        # The SDK's macOS folder when VULKAN_SDK names it, else where its installer puts it.
        set(sdk_lib "")
        if(DEFINED ENV{VULKAN_SDK})
            set(sdk_lib "$ENV{VULKAN_SDK}/lib")
        endif()
        find_file(DREAM_VULKAN_LOADER libvulkan.1.dylib PATHS ${sdk_lib} /usr/local/lib
            NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
        find_file(DREAM_MOLTENVK libMoltenVK.dylib PATHS ${sdk_lib} /usr/local/lib
            NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
        # Passed even when missing, so the package, not the configure, fails and says why.
        list(APPEND vulkan_arguments "-DVULKAN_LOADER=${DREAM_VULKAN_LOADER}"
            "-DMOLTENVK=${DREAM_MOLTENVK}")
    endif()

    set(package_dir "${CMAKE_CURRENT_BINARY_DIR}/${name}_package")
    set(app "${package_dir}/${display_name}.app")
    set(symbols_dir "")
    set(symbols "")
    if(DREAM_RELEASE_SYMBOLS)
        set(symbols_dir "$<$<CONFIG:Release>:${CMAKE_CURRENT_BINARY_DIR}/${name}_symbols>")
        set(symbols "$<$<CONFIG:Release>:${CMAKE_CURRENT_BINARY_DIR}/${name}_symbols/${name}.dSYM>")
    endif()
    set(minimum "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    if(minimum STREQUAL "")
        set(minimum "13.3")
    endif()
    _dream_apple_module_fragments(${name} macos info_fragments entitlement_fragments
        privacy_fragments)
    add_custom_target(${name}_package
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${package_dir}"
        COMMAND ${CMAKE_COMMAND} "-DNAME=${name}" "-DAPP=${app}"
            "-DEXECUTABLE=$<TARGET_FILE:${name}>" "-DPACK=$<TARGET_FILE:dream_pack>"
            "-DASSETS=${staged_dir}" "-DIDENTIFIER=${application_id}"
            "-DDISPLAY_NAME=${display_name}" "-DVERSION=${version}" "-DMINIMUM_MACOS=${minimum}"
            "-DINFO_PLISTS=${info_fragments}" "-DENTITLEMENTS=${entitlement_fragments}"
            "-DPRIVACY=${privacy_fragments}" ${vulkan_arguments} "-DSYMBOLS=${symbols_dir}" "-DICON=${icon}"
            -P "${DreamEngine_SOURCE_DIR}/cmake/DreamMacPackage.cmake"
        COMMENT "Packaging ${name} in ${app}"
        VERBATIM)
    add_dependencies(${name}_package ${name} dream_pack)

    add_custom_target(${name}_release
        COMMAND ${CMAKE_COMMAND} "-DNAME=${name}" "-DVERSION=${version}"
            "-DPLATFORM=${DREAM_PLATFORM}"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/${name}_release"
            "-DPACKAGE=${package_dir}" "-DSYMBOLS=${symbols}"
            -P "${DreamEngine_SOURCE_DIR}/cmake/DreamRelease.cmake"
        VERBATIM)
    add_dependencies(${name}_release ${name}_package)
endfunction()

# The orientation a configuration's [app] table names (ADR 0089): any, landscape or portrait, "any"
# when it names none. The runtime reads the same setting; an iOS app's Info.plist needs it too.
function(_dream_read_orientation file out_orientation)
    set(orientation any)
    set(table "")
    dream_read_lines("${file}" lines)
    foreach(line_number RANGE 1 ${lines_COUNT})
        set(line "${lines_${line_number}}")
        if(line MATCHES "^\\[([^]]*)\\]")
            set(table "${CMAKE_MATCH_1}")
        elseif(table STREQUAL "app" AND line MATCHES "^orientation[ \t]*=[ \t]*\"([^\"]*)\"")
            set(orientation "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    if(NOT orientation MATCHES "^(any|landscape|portrait)$")
        message(FATAL_ERROR "${file}: [app] orientation must be \"any\", \"landscape\" or "
                            "\"portrait\", not \"${orientation}\"")
    endif()
    set(${out_orientation} "${orientation}" PARENT_SCOPE)
endfunction()

# Signing for iPhones (ADR 0088), from outside the repository: a game's own project, an
# environment variable or the command line sets them, never a file that is committed.
set(DREAM_IOS_SIGNING_IDENTITY "$ENV{DREAM_IOS_SIGNING_IDENTITY}" CACHE STRING
    "The certificate for iPhone builds, as \"Apple Development: Jane Doe (AB12CD34EF)\"")
set(DREAM_IOS_PROVISIONING_PROFILE "$ENV{DREAM_IOS_PROVISIONING_PROFILE}" CACHE FILEPATH
    "The .mobileprovision file iPhone builds carry")
# Signing for Google Play (ADR 0136), from outside the repository too. The environment variable of
# the same name is read each time CMake configures, so a build folder made before it was set, as a
# release runner's, sees it.
set(DREAM_ANDROID_SIGNING "" CACHE STRING
    "The signing.properties file with a game's upload key, or \"debug\"; else the environment's")

# For a test iPhone: one bundle identifier for every package, so that a profile made for one app
# signs any game or check, each replacing the one installed before (ADR 0092).
set(DREAM_IOS_TEST_APPLICATION_ID "$ENV{DREAM_IOS_TEST_APPLICATION_ID}" CACHE STRING
    "A bundle identifier every iOS package takes in place of its own, for running checks")

# <name>_package, the game's .app in <name>_package/<display name>.app, and <name>_release, which
# makes the .ipa and zips its symbols apart (ADR 0048, 0088). The Simulator's app is signed ad hoc;
# an iPhone's with DREAM_IOS_SIGNING_IDENTITY and DREAM_IOS_PROVISIONING_PROFILE.
function(_dream_add_ios_package name staged_dir application_id display_name icon orientation)
    if(display_name STREQUAL "")
        set(display_name "${name}")
    endif()
    if(application_id STREQUAL "")
        set(application_id "org.dreamengine.${name}")
    endif()
    if(NOT DREAM_IOS_TEST_APPLICATION_ID STREQUAL "")
        set(application_id "${DREAM_IOS_TEST_APPLICATION_ID}")
    endif()
    get_target_property(version ${name} DREAM_GAME_VERSION)
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(sdk iphonesimulator)
    else()
        set(sdk iphoneos)
    endif()

    set(package_dir "${CMAKE_CURRENT_BINARY_DIR}/${name}_package")
    set(app "${package_dir}/${display_name}.app")
    set(ipa "${CMAKE_CURRENT_BINARY_DIR}/${name}_ipa/${name}.ipa")
    set(symbols_dir "")
    set(symbols "")
    if(DREAM_RELEASE_SYMBOLS)
        set(symbols_dir "$<$<CONFIG:Release>:${CMAKE_CURRENT_BINARY_DIR}/${name}_symbols>")
        set(symbols "$<$<CONFIG:Release>:${CMAKE_CURRENT_BINARY_DIR}/${name}_symbols/${name}.dSYM>")
    endif()
    _dream_apple_module_fragments(${name} ios info_fragments entitlement_fragments
        privacy_fragments)
    add_custom_target(${name}_package
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${package_dir}"
        COMMAND ${CMAKE_COMMAND} "-DNAME=${name}" "-DAPP=${app}"
            "-DEXECUTABLE=$<TARGET_FILE:${name}>" "-DASSETS=${staged_dir}"
            "-DINFO_PLISTS=${info_fragments}" "-DENTITLEMENTS=${entitlement_fragments}"
            "-DPRIVACY=${privacy_fragments}" "-DIDENTIFIER=${application_id}" "-DDISPLAY_NAME=${display_name}"
            "-DVERSION=${version}" "-DMINIMUM_IOS=${CMAKE_OSX_DEPLOYMENT_TARGET}" "-DSDK=${sdk}"
            "-DICON=${icon}" "-DORIENTATION=${orientation}" "-DSYMBOLS=${symbols_dir}"
            "-DIPA=${ipa}"
            "-DSIGNING_IDENTITY=${DREAM_IOS_SIGNING_IDENTITY}"
            "-DPROVISIONING_PROFILE=${DREAM_IOS_PROVISIONING_PROFILE}"
            -P "${DreamEngine_SOURCE_DIR}/cmake/DreamIosPackage.cmake"
        COMMENT "Packaging ${name} in ${app}"
        VERBATIM)
    add_dependencies(${name}_package ${name})

    add_custom_target(${name}_release
        COMMAND ${CMAKE_COMMAND} "-DNAME=${name}" "-DVERSION=${version}"
            "-DPLATFORM=${DREAM_PLATFORM}"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/${name}_release"
            "-DFILES=${ipa}" "-DSYMBOLS=${symbols}"
            -P "${DreamEngine_SOURCE_DIR}/cmake/DreamRelease.cmake"
        VERBATIM)
    add_dependencies(${name}_release ${name}_package)
endfunction()

# The game's version: DREAM_GAME_VERSION, a release's, or else `given`, or else the calling
# project's. Three whole numbers, which Android also needs as one, its versionCode: major * 10000 +
# minor * 100 + patch, so minor and patch stay below 100.
function(_dream_game_version name given out_version out_code)
    if(NOT DREAM_GAME_VERSION STREQUAL "")
        set(version "${DREAM_GAME_VERSION}")
    elseif(NOT given STREQUAL "")
        set(version "${given}")
    elseif(NOT PROJECT_VERSION STREQUAL "")
        set(version "${PROJECT_VERSION}")
    else()
        set(version "0.0.0")
    endif()
    if(NOT version MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
        message(FATAL_ERROR "${name}'s version '${version}' isn't <major>.<minor>.<patch>, three "
                            "whole numbers, such as 1.4.2")
    endif()
    set(major "${CMAKE_MATCH_1}")
    set(minor "${CMAKE_MATCH_2}")
    set(patch "${CMAKE_MATCH_3}")
    if(minor GREATER 99 OR patch GREATER 99 OR major GREATER 20000)
        message(FATAL_ERROR "${name}'s version '${version}' can't be an Android versionCode: "
                            "minor and patch go up to 99, and major to 20000")
    endif()
    math(EXPR code "${major} * 10000 + ${minor} * 100 + ${patch}")
    set(${out_version} "${version}" PARENT_SCOPE)
    set(${out_code} "${code}" PARENT_SCOPE)
endfunction()

# The version shown in a Windows program's file properties.
function(_dream_version_resource name version display_name)
    if(display_name STREQUAL "")
        set(display_name "${name}")
    endif()
    string(REPLACE "\"" "\"\"" display_name "${display_name}")
    string(REPLACE "." "," numbers "${version}")
    set(resource "${CMAKE_CURRENT_BINARY_DIR}/${name}_version.rc")
    # The file is written in UTF-8, which the resource compiler takes for the system's own letters
    # unless it is told.
    file(CONFIGURE OUTPUT "${resource}" CONTENT "#pragma code_page(65001)
1 VERSIONINFO
FILEVERSION ${numbers},0
PRODUCTVERSION ${numbers},0
FILEOS 0x40004
FILETYPE 0x1
BEGIN
    BLOCK \"StringFileInfo\"
    BEGIN
        BLOCK \"040904B0\"
        BEGIN
            VALUE \"FileDescription\", \"${display_name}\"
            VALUE \"ProductName\", \"${display_name}\"
            VALUE \"FileVersion\", \"${version}\"
            VALUE \"ProductVersion\", \"${version}\"
            VALUE \"InternalName\", \"${name}\"
            VALUE \"OriginalFilename\", \"${name}.exe\"
        END
    END
    BLOCK \"VarFileInfo\"
    BEGIN
        VALUE \"Translation\", 0x409, 1200
    END
END
" @ONLY)
    target_sources(${name} PRIVATE "${resource}")
endfunction()

# Stops the build unless `icon`, a whole path, is a square PNG of at least 1024x1024, reading its
# size from the file's first bytes. CMake configures again when the file changes, to check it again.
function(_dream_check_icon name icon)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${icon}")
    if(NOT EXISTS "${icon}" OR IS_DIRECTORY "${icon}")
        message(FATAL_ERROR "${name}'s ICON, ${icon}, doesn't exist")
    endif()
    # A PNG's signature, then its header: 13 bytes, "IHDR", and the width and height.
    file(READ "${icon}" header LIMIT 24 HEX)
    if(NOT header MATCHES "^89504e470d0a1a0a0000000d49484452(........)(........)$")
        message(FATAL_ERROR "${name}'s ICON, ${icon}, isn't a PNG image")
    endif()
    math(EXPR width "0x${CMAKE_MATCH_1}")
    math(EXPR height "0x${CMAKE_MATCH_2}")
    if(NOT width EQUAL height OR width LESS 1024)
        message(FATAL_ERROR "${name}'s ICON, ${icon}, is ${width}x${height}: it must be square, "
                            "and at least 1024x1024")
    endif()
endfunction()

# Makes `icon` into what `system`, windows or android, needs, with the icon cook tool (ADR 0138): for
# Windows, icon.ico and an icon.rc that names it, and for Android, a resource folder. Each image is
# made once, in a folder of its own under the build folder, which every game using it shares, as most
# use the engine's. Sets <out_dir> to that folder and <out_target> to the target that fills it.
#
# PC builds build the tool themselves; cross-compiled builds, such as Android's, take it from the
# dream-icon-cook port, which vcpkg builds for the build machine. Without the tool, a game with an
# ICON of its own stops, and another goes without: both are then set to nothing.
function(_dream_make_icon name icon system out_dir out_target)
    if(TARGET dream_icon_cook)
        set(cook "$<TARGET_FILE:dream_icon_cook>")
        set(cook_depends dream_icon_cook)
    else()
        file(GLOB cook_dirs "${VCPKG_INSTALLED_DIR}/*/tools/dream-icon-cook")
        find_program(DREAM_ICON_COOK dream_icon_cook HINTS ${cook_dirs} NO_DEFAULT_PATH
            NO_CMAKE_FIND_ROOT_PATH)
        if(NOT DREAM_ICON_COOK)
            set(problem "there is no icon cook tool: build with the engine's vcpkg.json, whose "
                        "dream-atlas-cook port brings it")
            string(JOIN "" problem ${problem})
            if(NOT icon STREQUAL DREAM_DEFAULT_ICON)
                message(FATAL_ERROR "${name} has an ICON, but ${problem}")
            endif()
            message(STATUS "${name} has the system's plain icon, as ${problem}")
            set(${out_dir} "" PARENT_SCOPE)
            set(${out_target} "" PARENT_SCOPE)
            return()
        endif()
        set(cook "${DREAM_ICON_COOK}")
        set(cook_depends "${DREAM_ICON_COOK}")
    endif()

    string(SHA1 key "${icon}")
    string(SUBSTRING "${key}" 0 12 key)
    set(dir "${CMAKE_BINARY_DIR}/dream_icons/${key}")
    set(${out_dir} "${dir}" PARENT_SCOPE)
    set(${out_target} dream_icon_${key} PARENT_SCOPE)
    if(TARGET dream_icon_${key})
        return()
    endif()
    file(MAKE_DIRECTORY "${dir}")
    if(system STREQUAL "windows")
        set(made "${dir}/icon.ico")
        set(output "${made}")
        file(CONFIGURE OUTPUT "${dir}/icon.rc" CONTENT "1 ICON \"icon.ico\"\n" @ONLY)
    else()
        set(made "${dir}/mipmap-anydpi-v26/dream_icon.xml")
        foreach(density IN ITEMS mdpi hdpi xhdpi xxhdpi xxxhdpi)
            list(APPEND made "${dir}/mipmap-${density}/dream_icon_image.png")
        endforeach()
        set(output "${dir}")
    endif()
    cmake_path(GET icon FILENAME file)
    add_custom_command(
        OUTPUT ${made}
        COMMAND "${cook}" ${system} "${icon}" "${output}"
        DEPENDS "${icon}" ${cook_depends}
        COMMENT "Making the icon ${file}"
        VERBATIM)
    add_custom_target(dream_icon_${key} DEPENDS ${made})
endfunction()

# The icon in a Windows program's resources, which Explorer, the taskbar and the game's window show:
# SDL gives its windows the program's first icon.
function(_dream_icon_resource name icon)
    _dream_make_icon(${name} "${icon}" windows dir target)
    if(NOT target)
        return()
    endif()
    add_dependencies(${name} ${target})
    # The resource compiler doesn't tell the build that it read the icon.
    set_source_files_properties("${dir}/icon.rc" PROPERTIES OBJECT_DEPENDS "${dir}/icon.ico")
    target_sources(${name} PRIVATE "${dir}/icon.rc")
endfunction()

# The project's texture cooker for this platform (ADR 0043): a file in one of
# DREAM_TEXTURE_COOKER_DIRS, the engine's own first, that defines how each image is cooked. Sets
# cooker, cooker_file and what the file sets, and, unless it is a cooker of none, DREAM_KTX.
macro(_dream_load_texture_cooker config_file)
    dream_read_cook_config("${config_file}" "${DREAM_PLATFORM}" cooker)
    set(cooker_file "")
    foreach(dir IN LISTS DREAM_TEXTURE_COOKER_DIRS)
        if(EXISTS "${dir}/${cooker}.cmake")
            set(cooker_file "${dir}/${cooker}.cmake")
            break()
        endif()
    endforeach()
    if(NOT cooker_file)
        message(FATAL_ERROR "${config_file} names the texture cooker \"${cooker}\", which none of "
                            "these folders has: ${DREAM_TEXTURE_COOKER_DIRS}")
    endif()
    unset(DREAM_TEXTURE_COOKER_NONE)
    unset(DREAM_TEXTURE_COOKER_DECODER)
    include("${cooker_file}")
    if(NOT DREAM_TEXTURE_COOKER_NONE)
        if(NOT COMMAND dream_texture_cooker_${cooker})
            message(FATAL_ERROR "${cooker_file} doesn't define dream_texture_cooker_${cooker}()")
        endif()
        file(GLOB ktx_dirs "${VCPKG_INSTALLED_DIR}/*/tools/ktx")
        find_program(DREAM_KTX ktx HINTS ${ktx_dirs} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH
            REQUIRED)
    endif()
endmacro()

# The texture decoder the project lists first for this platform, or empty.
function(_dream_first_texture_decoder config out)
    cmake_path(ABSOLUTE_PATH config NORMALIZE)
    dream_read_module_config("${config}" "${DREAM_PLATFORM}" modules)
    set(first "")
    if(modules_BACKENDS_texture_decoder)
        list(GET modules_BACKENDS_texture_decoder 0 first)
    endif()
    set(${out} "${first}" PARENT_SCOPE)
endfunction()

# Lists the files among the asset folders, given last, that match one of `patterns`, such as "*.glb":
# sets <out_sources> to where each is, and <out_relatives>, in the same order, to its path in its
# folder. Where two folders have the same file, only the later folder's is listed, as staging takes
# that one.
function(_dream_find_assets out_sources out_relatives patterns)
    set(sources "")
    set(relatives "")
    foreach(asset_dir IN LISTS ARGN)
        list(TRANSFORM patterns PREPEND "${asset_dir}/" OUTPUT_VARIABLE globs)
        file(GLOB_RECURSE found CONFIGURE_DEPENDS ${globs})
        foreach(source IN LISTS found)
            file(RELATIVE_PATH relative "${asset_dir}" "${source}")
            list(FIND relatives "${relative}" earlier)
            if(earlier GREATER -1)
                list(REMOVE_AT sources ${earlier})
                list(REMOVE_AT relatives ${earlier})
            endif()
            list(APPEND sources "${source}")
            list(APPEND relatives "${relative}")
        endforeach()
    endforeach()
    set(${out_sources} "${sources}" PARENT_SCOPE)
    set(${out_relatives} "${relatives}" PARENT_SCOPE)
endfunction()

# Removes from a game's generated assets what its build no longer makes, such as the cooked file of
# a texture that was deleted, renamed or is no longer cooked: it would still be staged, and shipped.
# The functions below add what they make to the game's DREAM_GENERATED_ASSETS property.
function(_dream_remove_stale_assets target output_dir)
    get_target_property(made ${target} DREAM_GENERATED_ASSETS)
    file(GLOB_RECURSE stale LIST_DIRECTORIES false "${output_dir}/*")
    if(made)
        list(REMOVE_ITEM stale ${made})
    endif()
    if(stale)
        file(REMOVE ${stale})
    endif()
endfunction()

# Cooks every PNG in a folder named "textures" among the asset folders into a KTX2 file of the same
# name in `output_dir`, with UASTC data and every mip level, compressed with zstd. The game loads it
# in place of the PNG and transcodes it for its GPU. Cooking runs on the build machine, with the
# ktx tool vcpkg builds for it. See docs/adr/0024-texture-cooking.md.
#
# Textures are colors, in sRGB, unless their names end in one of the suffixes below, which mark
# linear data such as normal maps, whose smaller levels must be made without sRGB's curve. Normal
# maps' smaller levels are also made unit length again. See docs/guides/materials.md.
function(_dream_cook_textures target output_dir config out_cooked)
    # Here rather than beside the function, so a game whose build adds the engine as a
    # subdirectory, as find_package(DreamEngine) does, sees them too.
    set(_DREAM_NORMAL_TEXTURE_SUFFIXES "_normal" "_normals" "_nrm")
    set(_DREAM_LINEAR_TEXTURE_SUFFIXES "_orm" "_metallic_roughness" "_mr" "_roughness" "_metallic"
        "_occlusion" "_ao" "_linear")
    _dream_load_texture_cooker("${config}")
    if(DREAM_TEXTURE_COOKER_NONE)
        set(${out_cooked} OFF PARENT_SCOPE)
        return()
    endif()

    set(outputs "")
    _dream_find_assets(sources relatives "*.png;*.PNG" ${ARGN})
    foreach(source relative IN ZIP_LISTS sources relatives)
        if(NOT "/${relative}" MATCHES "/textures/")
            continue()
        endif()
        string(REGEX REPLACE "\\.[Pp][Nn][Gg]$" ".ktx2" relative "${relative}")
        cmake_path(GET source STEM LAST_ONLY stem)
        string(TOLOWER "${stem}" stem)
        set(kind color)
        foreach(suffix IN LISTS _DREAM_NORMAL_TEXTURE_SUFFIXES _DREAM_LINEAR_TEXTURE_SUFFIXES)
            if(stem MATCHES "${suffix}$")
                list(FIND _DREAM_NORMAL_TEXTURE_SUFFIXES "${suffix}" normal_index)
                if(normal_index GREATER -1)
                    set(kind normal)
                else()
                    set(kind linear)
                endif()
                break()
            endif()
        endforeach()
        cmake_language(CALL dream_texture_cooker_${cooker} ${kind} arguments)
        set(output "${output_dir}/${relative}")
        # Joined with |, as a ; in a command's argument would split it.
        string(JOIN "|" cook "${DREAM_KTX}" create ${arguments} "${source}" "${output}")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} "-DCOOK=${cook}" "-DOUTPUT=${output}"
                "-DTIMEOUT=${DREAM_TEXTURE_COOK_TIMEOUT}" -P "${DREAM_COOK_TEXTURE_SCRIPT}"
            DEPENDS "${source}" "${cooker_file}" "${config}" "${DREAM_COOK_TEXTURE_SCRIPT}"
            COMMENT "Cooking ${relative} (${cooker})"
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()
    # The game must be able to read what the cooker made.
    if(outputs AND DREAM_TEXTURE_COOKER_DECODER)
        cmake_path(ABSOLUTE_PATH config NORMALIZE OUTPUT_VARIABLE config_path)
        _dream_first_texture_decoder("${config}" first_decoder)
        if(NOT first_decoder STREQUAL DREAM_TEXTURE_COOKER_DECODER)
            message(FATAL_ERROR "${config_path} cooks textures with \"${cooker}\", which the "
                "\"${DREAM_TEXTURE_COOKER_DECODER}\" texture decoder reads, so "
                "[modules.${DREAM_PLATFORM}] must list it first: "
                "texture_decoder = [\"${DREAM_TEXTURE_COOKER_DECODER}\"]. "
                "Or cook no textures: [cook] textures = \"none\".")
        endif()
    endif()
    if(outputs)
        add_custom_target(${target}_textures DEPENDS ${outputs})
        set_property(TARGET ${target} APPEND PROPERTY DREAM_GENERATED_ASSETS ${outputs})
    endif()
    set(${out_cooked} ON PARENT_SCOPE)
endfunction()

# The model cook tool: sets `cook` to run it, and `cook_depends` to what a command running it depends
# on, or both to nothing where there is none. PC builds build the tool themselves; cross-compiled
# builds, such as Android's, take it from the dream-model-cook port, which vcpkg builds for the
# build machine.
macro(_dream_find_model_cook)
    if(TARGET dream_model_cook)
        set(cook "$<TARGET_FILE:dream_model_cook>")
        set(cook_depends dream_model_cook)
    else()
        file(GLOB cook_dirs "${VCPKG_INSTALLED_DIR}/*/tools/dream-model-cook")
        find_program(DREAM_MODEL_COOK dream_model_cook HINTS ${cook_dirs} NO_DEFAULT_PATH
            NO_CMAKE_FIND_ROOT_PATH)
        set(cook "")
        set(cook_depends "")
        if(DREAM_MODEL_COOK)
            set(cook "${DREAM_MODEL_COOK}")
            set(cook_depends "${DREAM_MODEL_COOK}")
        endif()
    endif()
endmacro()

# Cooks the images inside every .glb model, as Blender exports them, with the project's texture
# cooker: writes each model to `output_dir` with them cooked, which the game ships in place of its
# source. What each material uses an image for says how it is cooked. Sets <out_cooked> to whether
# it does; a project whose first texture decoder can't read them, or that cooks no textures, keeps
# its models as they are. See docs/adr/0144-textures-inside-models.md.
function(_dream_cook_model_images target output_dir config out_cooked)
    set(${out_cooked} OFF PARENT_SCOPE)
    set(cooks OFF)
    if(DREAM_COOK_TEXTURES AND DREAM_COOK_MODELS)
        _dream_find_assets(models relatives "*.glb" ${ARGN})
        _dream_load_texture_cooker("${config}")
        _dream_find_model_cook()
        _dream_first_texture_decoder("${config}" first_decoder)
        if(NOT cook OR DREAM_TEXTURE_COOKER_NONE)
            set(cooks OFF)
        elseif(NOT DREAM_TEXTURE_COOKER_DECODER OR
                first_decoder STREQUAL DREAM_TEXTURE_COOKER_DECODER)
            set(cooks ON)
        elseif(models)
            # Not an error, as it is for texture files: what is inside models isn't known until they
            # are built, and a game whose models have no images needs no decoder.
            message(STATUS "${target}: images inside models aren't cooked, as \"${cooker}\" needs "
                "texture_decoder = [\"${DREAM_TEXTURE_COOKER_DECODER}\"] first")
        endif()
    endif()
    if(NOT cooks)
        return()
    endif()

    foreach(use IN ITEMS color normal linear)
        cmake_language(CALL dream_texture_cooker_${cooker} ${use} arguments)
        # Joined with |, as a ; in a command's argument would split it.
        list(JOIN arguments "|" ${use}_arguments)
    endforeach()
    set(script "${DreamEngine_SOURCE_DIR}/cmake/DreamCookModelImages.cmake")
    set(outputs "")
    foreach(source relative IN ZIP_LISTS models relatives)
        set(output "${output_dir}/${relative}")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} "-DMODEL=${source}" "-DOUTPUT=${output}"
                "-DFOLDER=${CMAKE_CURRENT_BINARY_DIR}/${target}_model_images/${relative}"
                "-DMODEL_COOK=${cook}" "-DKTX=${DREAM_KTX}" "-DCOLOR=${color_arguments}"
                "-DNORMAL=${normal_arguments}" "-DLINEAR=${linear_arguments}"
                "-DTIMEOUT=${DREAM_TEXTURE_COOK_TIMEOUT}" -P "${script}"
            DEPENDS "${source}" "${cooker_file}" "${script}" "${DREAM_COOK_TEXTURE_SCRIPT}"
                ${cook_depends}
            COMMENT "Cooking the images in ${relative} (${cooker})"
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()
    if(outputs)
        add_custom_target(${target}_model_images DEPENDS ${outputs})
        set_property(TARGET ${target} APPEND PROPERTY DREAM_GENERATED_ASSETS ${outputs})
        set(${out_cooked} ON PARENT_SCOPE)
    endif()
endfunction()

# Makes every .glb model's levels of detail and builds its clips with the model cook tool, into a
# .lods and a .clips file of the same name, which the runtime reads in place of making them as the
# model loads (ADR 0042, 0072). With `images_cooked`, they are made from the models that
# _dream_cook_model_images wrote to `output_dir`, which the game ships. Without the tool, nothing is
# cooked, and the runtime makes the versions as models load. See
# docs/adr/0042-cooked-levels-of-detail.md.
function(_dream_cook_models target output_dir config images_cooked)
    _dream_find_model_cook()
    if(NOT cook)
        message(STATUS "${target}: no model cook tool, so levels of detail are made as models load")
        return()
    endif()
    cmake_path(ABSOLUTE_PATH config NORMALIZE)

    set(outputs "")
    _dream_find_assets(sources relatives "*.glb" ${ARGN})
    foreach(source relative IN ZIP_LISTS sources relatives)
        string(REGEX REPLACE "\\.glb$" "" stem "${relative}")
        set(output "${output_dir}/${stem}.lods")
        set(clips "${output_dir}/${stem}.clips")
        # Files the model names, such as textures, are beside its source.
        cmake_path(GET source PARENT_PATH folder)
        set(model "${source}")
        if(images_cooked)
            set(model "${output_dir}/${relative}")
        endif()
        # With the modules of the platform the game is for, whose table it reads as it runs.
        add_custom_command(
            OUTPUT "${output}" "${clips}"
            COMMAND "${cook}" "${model}" "${output}" "${config}" "${DREAM_PLATFORM}" "${clips}"
                "${folder}"
            DEPENDS "${model}" "${config}" ${cook_depends}
            COMMENT "Cooking ${relative}"
            VERBATIM)
        list(APPEND outputs "${output}" "${clips}")
    endforeach()
    if(outputs)
        add_custom_target(${target}_models DEPENDS ${outputs})
        set_property(TARGET ${target} APPEND PROPERTY DREAM_GENERATED_ASSETS ${outputs})
    endif()
endfunction()

# Packs the folders of images that the game's [atlases] tables name into an image and a .atlas file
# each, in the generated assets' "atlases" folder, with the atlas cook tool. PC builds build the
# tool themselves; cross-compiled builds, such as Android's, take it from the dream-atlas-cook port.
# Sets <out_packed> to the folders packed, relative to the assets' root, so staging leaves their
# images out: the game reads them from the atlas. See docs/adr/0052-sprite-atlases.md.
function(_dream_cook_atlases target output_dir config out_packed)
    set(${out_packed} "" PARENT_SCOPE)
    dream_read_atlas_config("${config}" atlases)
    if(NOT atlases)
        return()
    endif()
    if(TARGET dream_atlas_cook)
        set(cook "$<TARGET_FILE:dream_atlas_cook>")
        set(cook_depends dream_atlas_cook)
    else()
        file(GLOB cook_dirs "${VCPKG_INSTALLED_DIR}/*/tools/dream-atlas-cook")
        find_program(DREAM_ATLAS_COOK dream_atlas_cook HINTS ${cook_dirs} NO_DEFAULT_PATH
            NO_CMAKE_FIND_ROOT_PATH)
        if(NOT DREAM_ATLAS_COOK)
            message(FATAL_ERROR "${target} packs atlases, but there is no atlas cook tool: build "
                "with the engine's vcpkg.json, whose dream-atlas-cook port makes it")
        endif()
        set(cook "${DREAM_ATLAS_COOK}")
        set(cook_depends "${DREAM_ATLAS_COOK}")
    endif()

    set(outputs "")
    set(packed "")
    foreach(atlas IN LISTS atlases)
        string(REPLACE "|" ";" atlas "${atlas}")
        list(GET atlas 0 atlas_name)
        list(GET atlas 1 folder)
        list(GET atlas 2 padding)
        list(GET atlas 3 max_size)
        # The folder, in whichever of the asset folders holds it; a later one wins, as in staging.
        set(source_dir "")
        foreach(asset_dir IN LISTS ARGN)
            if(IS_DIRECTORY "${asset_dir}/${folder}")
                set(source_dir "${asset_dir}/${folder}")
            endif()
        endforeach()
        if(source_dir STREQUAL "")
            message(FATAL_ERROR "${config}: atlas '${atlas_name}' packs assets:/${folder}, which "
                                "none of ${target}'s asset folders has")
        endif()
        file(GLOB_RECURSE images CONFIGURE_DEPENDS "${source_dir}/*.png")
        set(image "${output_dir}/atlases/${atlas_name}.png")
        set(description "${output_dir}/atlases/${atlas_name}.atlas")
        add_custom_command(
            OUTPUT "${image}" "${description}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}/atlases"
            COMMAND "${cook}" "${source_dir}" "${image}" "${description}" ${padding} ${max_size}
            DEPENDS ${images} "${config}" ${cook_depends}
            COMMENT "Packing atlas ${atlas_name} from assets:/${folder}"
            VERBATIM)
        list(APPEND outputs "${image}" "${description}")
        list(APPEND packed "${folder}")
    endforeach()
    add_custom_target(${target}_atlases DEPENDS ${outputs})
    set_property(TARGET ${target} APPEND PROPERTY DREAM_GENERATED_ASSETS ${outputs})
    set(${out_packed} "${packed}" PARENT_SCOPE)
endfunction()

# SPIRV-Cross, which vcpkg installs for the build machine like slangc.
macro(_dream_find_spirv_cross)
    file(GLOB spirv_cross_dirs "${VCPKG_INSTALLED_DIR}/*/tools/spirv-cross")
    find_program(DREAM_SPIRV_CROSS spirv-cross HINTS ${spirv_cross_dirs}
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
endmacro()

# The shader relax tool, which turns SPIR-V shaders' halves into floats marked RelaxedPrecision
# (ADR 0078). PC builds build it themselves; cross-compiled builds, such as Android's, take it from
# the dream-shader-relax port, which vcpkg builds for the build machine. Sets `relax` to run it and
# `relax_depends` to what a command running it depends on.
macro(_dream_find_shader_relax)
    if(TARGET dream_shader_relax)
        set(relax "$<TARGET_FILE:dream_shader_relax>")
        set(relax_depends dream_shader_relax)
    else()
        file(GLOB relax_dirs "${VCPKG_INSTALLED_DIR}/*/tools/dream-shader-relax")
        find_program(DREAM_SHADER_RELAX dream_shader_relax HINTS ${relax_dirs} NO_DEFAULT_PATH
            NO_CMAKE_FIND_ROOT_PATH)
        if(NOT DREAM_SHADER_RELAX)
            message(FATAL_ERROR "There is no shader relax tool to compile SPIR-V shaders with: "
                "build with the engine's vcpkg.json, whose dream-shader-relax port makes it")
        endif()
        set(relax "${DREAM_SHADER_RELAX}")
        set(relax_depends "${DREAM_SHADER_RELAX}")
    endif()
endmacro()

# Sets metal_sdk and metal_options in the caller for compiling Metal libraries for the platform
# being built (ADR 0091), or leaves metal_sdk empty where Xcode's Metal Toolchain isn't installed
# or DREAM_METAL_LIBRARIES is off: the metal backend then compiles the source when loading it.
function(_dream_find_metal_compiler)
    set(sdk "")
    set(options "")
    if(APPLE AND (NOT DEFINED DREAM_METAL_LIBRARIES OR DREAM_METAL_LIBRARIES))
        set(minimum "${CMAKE_OSX_DEPLOYMENT_TARGET}")
        if(CMAKE_SYSTEM_NAME STREQUAL "iOS" AND CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
            set(sdk iphonesimulator)
            set(minimum_option -mios-simulator-version-min=)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
            set(sdk iphoneos)
            set(minimum_option -mios-version-min=)
        else()
            set(sdk macosx)
            set(minimum_option -mmacosx-version-min=)
        endif()
        if(NOT minimum STREQUAL "")
            set(options "${minimum_option}${minimum}")
        endif()
        execute_process(COMMAND xcrun -sdk ${sdk} metal --version
            RESULT_VARIABLE result OUTPUT_QUIET ERROR_QUIET)
        if(NOT result EQUAL 0)
            get_property(told GLOBAL PROPERTY _DREAM_TOLD_ABOUT_METAL)
            if(NOT told)
                message(STATUS "Xcode's Metal Toolchain isn't installed, so Metal shaders are "
                    "compiled when games load them. To compile them at build time, run "
                    "`xcodebuild -downloadComponent MetalToolchain` and configure again.")
                set_property(GLOBAL PROPERTY _DREAM_TOLD_ABOUT_METAL TRUE)
            endif()
            set(sdk "")
            set(options "")
        endif()
    endif()
    set(metal_sdk "${sdk}" PARENT_SCOPE)
    set(metal_options "${options}" PARENT_SCOPE)
endfunction()

# Sets dxc_dir in the caller to the folder of Microsoft's shader compiler, through which Slang makes
# DXIL for Direct3D 12's newer shaders (ADR 0205). The Windows SDK has it, and signs them with the
# library beside it, without which Windows refuses them.
function(_dream_find_dxc)
    if(NOT DREAM_DXC)
        cmake_path(CONVERT "$ENV{WindowsSdkVerBinPath}" TO_CMAKE_PATH_LIST sdk_dirs NORMALIZE)
        set(program_files "ProgramFiles(x86)")
        file(GLOB kits LIST_DIRECTORIES TRUE "$ENV{${program_files}}/Windows Kits/10/bin/10.*")
        list(SORT kits COMPARE NATURAL ORDER DESCENDING)
        set(hints "")
        foreach(dir IN LISTS sdk_dirs kits)
            if(NOT dir STREQUAL "" AND EXISTS "${dir}/x64/dxil.dll")
                list(APPEND hints "${dir}/x64")
            endif()
        endforeach()
        find_file(DREAM_DXC dxcompiler.dll HINTS ${hints} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH
            DOC "Microsoft's shader compiler, from the Windows SDK")
        if(NOT DREAM_DXC)
            message(FATAL_ERROR "There is no dxcompiler.dll to compile Direct3D 12's shaders for "
                "rays and mesh shaders with: install a Windows SDK of 10.0.20348 or newer, or set "
                "DREAM_DXC to the file, with dxil.dll beside it")
        endif()
    endif()
    cmake_path(GET DREAM_DXC PARENT_PATH dir)
    set(dxc_dir "${dir}" PARENT_SCOPE)
endfunction()

# Adds the command that compiles one stage of one Slang shader to `output`. `format` is one of
# dream_module_shader_formats', `what` names the shader in the build's output, `options` are more for
# slangc, such as include folders, and the shader is compiled again when one of `depends` changes.
function(_dream_shader_command output source stage format what options depends)
    string(REPLACE "|" ";" format "${format}")
    list(GET format 0 suffix)
    list(GET format 1 slang_target)
    list(GET format 2 profile)
    cmake_path(GET output PARENT_PATH output_dir)
    # Slang calls a task shader by Direct3D's name.
    set(slang_stage ${stage})
    if(stage STREQUAL "task")
        set(slang_stage amplification)
    endif()
    # Joined with |, as a ; in a command's argument would split it.
    list(JOIN options "|" joined_options)

    # vcpkg installs this for the build machine, in a folder named after that machine's triplet.
    file(GLOB slang_dirs "${VCPKG_INSTALLED_DIR}/*/tools/shader-slang")
    find_program(DREAM_SLANGC slangc HINTS ${slang_dirs}
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)

    # Shaders give push constants a DirectX register next to [[vk::push_constant]] (ADR 0013). When
    # compiling SPIR-V, Slang also reads that register as a Vulkan binding, as DXC would, and warns
    # that it overlaps the texture's binding even though a push constant gets no binding at all.
    # Warning 39001 is that false alarm, so it is turned off.
    set(common_options -matrix-layout-column-major -warnings-disable 39001)

    # The passes of forward_hd draw the same triangles twice and must round alike, so the graphics
    # card's driver may not shorten their sums (exact.slang). Slang's SPIR-V takes that only for a
    # whole stage. OpenGL ES would need an extension for it, and has no forward_hd to draw.
    cmake_path(GET source STEM source_stem)
    if(source_stem MATCHES "^hd_(forward|prepass)" AND stage MATCHES "^(vertex|mesh)$" AND
       slang_target MATCHES "^(spirv|glsl|dxil)$")
        list(APPEND options -fp-mode precise)
        list(JOIN options "|" joined_options)
    endif()

    if(slang_target STREQUAL "metal")
        # The Metal Shading Language, with storage buffers moved clear of the uniform
        # blocks and each binding checked (ADR 0090), compiled into a Metal library
        # where Xcode's Metal compiler is installed (ADR 0091).
        _dream_find_metal_compiler()
        set(script "${DreamEngine_SOURCE_DIR}/cmake/DreamMetalShader.cmake")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
            COMMAND ${CMAKE_COMMAND} -DSLANGC=${DREAM_SLANGC} -DSOURCE=${source}
                -DSTAGE=${stage} -DOUTPUT=${output} -DMETAL_SDK=${metal_sdk}
                -DMETAL_OPTIONS=${metal_options}
                "-DOPTIONS=${joined_options}" -P "${script}"
            DEPENDS ${depends} "${script}"
            COMMENT "Compiling ${what} to ${suffix}"
            VERBATIM)
    elseif(slang_target STREQUAL "glsl" OR slang_target STREQUAL "essl")
        # Through SPIR-V and SPIRV-Cross, for the OpenGL backends (ADR 0026). The
        # profile is the GLSL version.
        _dream_find_spirv_cross()
        _dream_find_shader_relax()
        set(script "${DreamEngine_SOURCE_DIR}/cmake/DreamCrossCompileShader.cmake")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
            COMMAND ${CMAKE_COMMAND} -DSLANGC=${DREAM_SLANGC}
                -DSPIRV_CROSS=${DREAM_SPIRV_CROSS} -DSHADER_RELAX=${relax}
                -DSOURCE=${source}
                -DSTAGE=${stage} -DOUTPUT=${output} -DLANGUAGE=${slang_target}
                -DVERSION=${profile} "-DOPTIONS=${joined_options}" -P "${script}"
            DEPENDS ${depends} "${script}" ${relax_depends}
            COMMENT "Compiling ${what} to ${suffix}"
            VERBATIM)
    else()
        # Shaders can tell SPIR-V apart, where some semantics differ (ADR 0066), and
        # its halves become floats marked RelaxedPrecision (ADR 0078).
        set(target_options "")
        set(relax_commands "")
        set(relax_depends "")
        if(slang_target STREQUAL "spirv")
            # Shadow comparisons gather texels (ADR 0081), which SPIR-V 1.3 needs a capability for.
            set(target_options -DDREAM_SPIRV=1 -capability spvImageGatherExtended)
            _dream_find_shader_relax()
            set(relax_commands COMMAND "${relax}" "${output}" "${output}")
        elseif(slang_target MATCHES "^(dxbc|dxil)$")
            # And Direct3D's, which trace rays as SPIR-V does (ADR 0205).
            set(target_options -DDREAM_DIRECTX=1)
            if(slang_target STREQUAL "dxil")
                _dream_find_dxc()
                list(APPEND target_options -dxc-path "${dxc_dir}")
            endif()
        endif()
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
            COMMAND "${DREAM_SLANGC}" "${source}"
                -target ${slang_target} -profile ${profile}
                ${common_options} ${target_options} ${options}
                -entry ${stage}_main -stage ${slang_stage}
                -o "${output}"
            ${relax_commands}
            DEPENDS ${depends} ${relax_depends}
            COMMENT "Compiling ${what} to ${suffix}"
            VERBATIM)
    endif()
endfunction()

# Compiles Slang shaders on the build machine, so a game ships only the compiled result. `formats`
# is the list from dream_module_shader_formats, and every shader is compiled once per format: its
# vertex and fragment stages, or for a file whose name ends in _compute, its compute stage alone
# (ADR 0064), or in _clusters, its task and mesh stages (ADR 0194). That last one, and those whose name
# ends in _rays or _rays_compute, which trace rays (ADR 0200), are compiled for the formats marked
# "newer" alone (ADR 0205). <out_dir_var> is set to the folder holding them as
# shaders/<stem>.<stage><suffix>, which the game stages with its assets.
#
# Most games list the same shaders in the same formats, so each such set is compiled once, into a
# folder of its own under the build folder, and every game using it shares it. Compiling it for
# each game made a build of the samples run tens of thousands of identical compiles.
function(_dream_compile_shaders target out_dir_var formats)
    set(absolute_sources "")
    foreach(source IN LISTS ARGN)
        cmake_path(ABSOLUTE_PATH source NORMALIZE)
        list(APPEND absolute_sources "${source}")
    endforeach()
    list(SORT absolute_sources)
    string(SHA1 set_key "${formats}|${absolute_sources}|${CMAKE_OSX_DEPLOYMENT_TARGET}")
    string(SUBSTRING "${set_key}" 0 12 set_key)
    set(set_dir "${CMAKE_BINARY_DIR}/dream_shader_sets/${set_key}")
    set(${out_dir_var} "${set_dir}" PARENT_SCOPE)

    # The set's target, made by the first game that uses it. Another game only waits for it.
    set(set_target dream_shader_set_${set_key})
    add_custom_target(${target}_shaders)
    add_dependencies(${target} ${target}_shaders)
    if(TARGET ${set_target})
        add_dependencies(${target}_shaders ${set_target})
        return()
    endif()
    set(output_dir "${set_dir}/shaders")

    # A shader may #include another, such as forward_masked.slang including forward.slang, or a file
    # that is only included, such as skinning.slang, so each is compiled again when any Slang file
    # beside the target's shaders changes. There are only a few.
    set(all_sources "")
    foreach(source IN LISTS ARGN)
        cmake_path(ABSOLUTE_PATH source NORMALIZE)
        cmake_path(GET source PARENT_PATH source_dir)
        file(GLOB neighbours CONFIGURE_DEPENDS "${source_dir}/*.slang")
        list(APPEND all_sources "${source}" ${neighbours})
    endforeach()
    list(REMOVE_DUPLICATES all_sources)

    set(outputs "")
    foreach(format IN LISTS formats)
        string(REGEX REPLACE "\\|.*" "" suffix "${format}")
        string(REGEX MATCH "\\|newer$" newer "${format}")
        foreach(source IN LISTS ARGN)
            cmake_path(ABSOLUTE_PATH source NORMALIZE)
            cmake_path(GET source STEM stem)

            set(needs_newer FALSE)
            if(stem MATCHES "_rays_compute$")
                set(needs_newer TRUE)
                set(stages compute)
            elseif(stem MATCHES "_compute$")
                set(stages compute)
            elseif(stem MATCHES "_clusters$")
                set(needs_newer TRUE)
                set(stages task mesh)
            elseif(stem MATCHES "_rays$")
                set(needs_newer TRUE)
                set(stages vertex fragment)
            else()
                set(stages vertex fragment)
            endif()
            if(newer AND NOT needs_newer)
                # Direct3D 12 takes no mesh shader with a fragment shader of the older kind, so the
                # ones that go with them are compiled both ways. Vulkan takes either.
                if(NOT format MATCHES "\\|dxil\\|" OR
                   NOT stem MATCHES "^hd_(forward|prepass)(_masked)?(_fog)?(_light_shadows)?$")
                    continue()
                endif()
                set(stages fragment)
            elseif(needs_newer AND NOT newer)
                continue()
            endif()
            foreach(stage IN LISTS stages)
                string(SUBSTRING ${stage} 0 4 short_stage)
                set(output "${output_dir}/${stem}.${short_stage}${suffix}")
                _dream_shader_command("${output}" "${source}" ${stage} "${format}"
                    "${stem} ${stage} shader" "" "${all_sources}")
                list(APPEND outputs "${output}")
            endforeach()
        endforeach()
    endforeach()

    add_custom_target(${set_target} DEPENDS ${outputs})
    add_dependencies(${target}_shaders ${set_target})
endfunction()

# Compiles the game's material shaders through the renderer modules' (ADR 0143): each file of ARGN,
# once for each of the `vertex` and `fragment` shaders and each format, into
# shaders/materials/<file>/<shader>.<stage><suffix>, with where each of its parameters is, for that
# format, in shaders/materials/<file>/parameters<suffix>.toml. <out_dir_var> is set to the folder
# that holds them. As with other shaders, games with the same ones share them.
function(_dream_compile_material_shaders target out_dir_var formats vertex fragment)
    string(SHA1 set_key "${formats}|${vertex}|${fragment}|${ARGN}|${CMAKE_OSX_DEPLOYMENT_TARGET}")
    string(SUBSTRING "${set_key}" 0 12 set_key)
    set(set_dir "${CMAKE_BINARY_DIR}/dream_shader_sets/${set_key}")
    set(${out_dir_var} "${set_dir}" PARENT_SCOPE)
    set(set_target dream_shader_set_${set_key})
    add_custom_target(${target}_material_shaders)
    add_dependencies(${target} ${target}_material_shaders)
    if(TARGET ${set_target})
        add_dependencies(${target}_material_shaders ${set_target})
        return()
    endif()

    set(contract_dir "${DreamEngine_SOURCE_DIR}/interfaces/renderer/shaders")
    file(GLOB depends CONFIGURE_DEPENDS "${contract_dir}/dream/*.slang")
    foreach(source IN LISTS vertex fragment)
        cmake_path(GET source PARENT_PATH source_dir)
        file(GLOB neighbours CONFIGURE_DEPENDS "${source_dir}/*.slang")
        list(APPEND depends ${neighbours})
    endforeach()
    list(REMOVE_DUPLICATES depends)
    set(script "${DreamEngine_SOURCE_DIR}/cmake/DreamMaterialParameters.cmake")

    set(outputs "")
    foreach(material IN LISTS ARGN)
        cmake_path(GET material STEM name)
        cmake_path(GET material PARENT_PATH material_dir)
        file(GLOB neighbours CONFIGURE_DEPENDS "${material_dir}/*.slang")
        # What the renderer's shaders include in the game's name. Not among the game's assets.
        set(source_dir "${CMAKE_BINARY_DIR}/dream_material_sources/${set_key}/${name}")
        file(CONFIGURE OUTPUT "${source_dir}/dream_material_source.slang" CONTENT
"// Made by the build for ${name} (ADR 0143).
#include \"dream/material_prelude.slang\"
#include \"${material}\"
" @ONLY)
        set(options -DDREAM_MATERIAL=1 "-I${source_dir}" "-I${contract_dir}" "-I${material_dir}")
        set(output_dir "${set_dir}/shaders/materials/${name}")
        foreach(format IN LISTS formats)
            string(REGEX REPLACE "\\|.*" "" suffix "${format}")
            foreach(stage IN ITEMS vertex fragment)
                string(SUBSTRING ${stage} 0 4 short_stage)
                foreach(source IN LISTS ${stage})
                    cmake_path(GET source STEM stem)
                    set(output "${output_dir}/${stem}.${short_stage}${suffix}")
                    _dream_shader_command("${output}" "${source}" ${stage} "${format}"
                        "material shader ${name} in ${stem} ${stage}" "${options}"
                        "${depends};${neighbours};${material}")
                    list(APPEND outputs "${output}")
                endforeach()
            endforeach()

            # The compiler says where it put each parameter, which differs between formats.
            string(REPLACE "|" ";" parts "${format}")
            list(GET parts 1 slang_target)
            list(GET parts 2 profile)
            list(GET fragment 0 source)
            list(JOIN options "|" joined_options)
            set(output "${output_dir}/parameters${suffix}.toml")
            add_custom_command(
                OUTPUT "${output}"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
                COMMAND ${CMAKE_COMMAND} -DSLANGC=${DREAM_SLANGC} -DSOURCE=${source}
                    -DMATERIAL=${material} -DOUTPUT=${output} -DFORMAT=${slang_target}
                    -DPROFILE=${profile} "-DOPTIONS=${joined_options}" -P "${script}"
                DEPENDS ${depends} ${neighbours} "${material}" "${script}"
                COMMENT "Reading material shader ${name}'s parameters for ${suffix}"
                VERBATIM)
            list(APPEND outputs "${output}")
        endforeach()
    endforeach()

    add_custom_target(${set_target} DEPENDS ${outputs})
    add_dependencies(${target}_material_shaders ${set_target})
endfunction()

function(_dream_add_apk name native_dir asset_dirs application_id display_name icon)
    # The APK has to carry the C++ runtime that the game was linked against.
    find_file(DREAM_LIBCXX_SHARED libc++_shared.so
        PATHS "${ANDROID_TOOLCHAIN_ROOT}/sysroot/usr/lib/aarch64-linux-android"
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    add_custom_command(TARGET ${name} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DREAM_LIBCXX_SHARED}"
            "${native_dir}/${ANDROID_ABI}/libc++_shared.so"
        VERBATIM)

    if(NOT DEFINED ENV{ANDROID_HOME})
        message(STATUS "ANDROID_HOME is not set, so there is no ${name}_apk target.")
        return()
    endif()

    # Backends can ship Java code that has to be compiled into the APK, Android resources, and
    # elements for its manifest (ADR 0093).
    get_target_property(module_dirs ${name} DREAM_MODULE_DIRS)
    set(java_dirs "")
    set(res_dirs "")
    set(manifest_parts "")
    set(application_parts "")
    foreach(module_dir IN LISTS module_dirs)
        if(IS_DIRECTORY "${module_dir}/android/java")
            list(APPEND java_dirs "${module_dir}/android/java")
        endif()
        if(IS_DIRECTORY "${module_dir}/android/res")
            list(APPEND res_dirs "${module_dir}/android/res")
        endif()
        if(EXISTS "${module_dir}/android/manifest.xml")
            list(APPEND manifest_parts "${module_dir}/android/manifest.xml")
        endif()
        if(EXISTS "${module_dir}/android/application.xml")
            list(APPEND application_parts "${module_dir}/android/application.xml")
        endif()
    endforeach()
    # The game's icon, a resource folder that the build makes (ADR 0138).
    set(icon_resource "")
    _dream_make_icon(${name} "${icon}" android icon_dir icon_target)
    if(icon_target)
        list(APPEND res_dirs "${icon_dir}")
        set(icon_resource "@mipmap/dream_icon")
    endif()
    list(JOIN java_dirs "," java_dirs)
    list(JOIN res_dirs "," res_dirs)
    list(JOIN manifest_parts "," manifest_parts)
    list(JOIN application_parts "," application_parts)
    dream_module_android_dependencies(${name} dependencies)
    list(JOIN dependencies "," dependencies)
    list(JOIN asset_dirs "," asset_dirs)

    if(CMAKE_HOST_WIN32)
        set(gradle "${DreamEngine_SOURCE_DIR}/templates/android/gradlew.bat")
    else()
        set(gradle sh "${DreamEngine_SOURCE_DIR}/templates/android/gradlew")
    endif()

    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(variant Debug)
        # Debug libraries keep their symbols in the APK, for debugging on the device.
        set(keep_symbols true)
    else()
        set(variant Release)
        # Release libraries go to Gradle with their symbols, which it strips from what ships and
        # puts into the bundle for Google Play (ADR 0048).
        set(keep_symbols false)
    endif()

    dream_module_android_permissions(${name} permissions)
    list(JOIN permissions "," permissions)
    get_target_property(version ${name} DREAM_GAME_VERSION)
    get_target_property(version_code ${name} DREAM_GAME_VERSION_CODE)

    # Gradle strips with the NDK the game was built with, which it takes only by its exact version.
    set(ndk_version "")
    if(EXISTS "${CMAKE_ANDROID_NDK}/source.properties")
        file(STRINGS "${CMAKE_ANDROID_NDK}/source.properties" revision REGEX "^Pkg\\.Revision")
        string(REGEX REPLACE "^Pkg\\.Revision[ \t]*=[ \t]*" "" ndk_version "${revision}")
    endif()

    # What a release is signed with. One to publish, a bundle or <name>_release, must say.
    set(signing "${DREAM_ANDROID_SIGNING}")
    if(signing STREQUAL "")
        set(signing "$ENV{DREAM_ANDROID_SIGNING}")
    endif()
    if(NOT signing STREQUAL "" AND NOT signing STREQUAL "debug")
        file(TO_CMAKE_PATH "${signing}" signing)
        cmake_path(ABSOLUTE_PATH signing BASE_DIRECTORY "${CMAKE_SOURCE_DIR}" NORMALIZE)
    endif()
    set(needs_signing "")
    if(variant STREQUAL "Release")
        set(needs_signing "-PdreamNeedsSigning=true")
    endif()

    set(output_dir "${CMAKE_CURRENT_BINARY_DIR}/${name}_apk")
    set(gradle_properties
        "-PdreamSigning=${signing}"
        "-PdreamBuildDir=${output_dir}"
        "-PdreamApplicationId=${application_id}"
        "-PdreamDisplayName=${display_name}"
        "-PdreamIcon=${icon_resource}"
        "-PdreamNativeDir=${native_dir}"
        "-PdreamAssetDirs=${asset_dirs}"
        "-PdreamJavaDirs=${java_dirs}"
        "-PdreamPermissions=${permissions}"
        "-PdreamResDirs=${res_dirs}"
        "-PdreamManifestParts=${manifest_parts}"
        "-PdreamApplicationParts=${application_parts}"
        "-PdreamDependencies=${dependencies}"
        # Store SDKs, such as Play Billing, are AndroidX libraries, which Gradle needs this for.
        "-Pandroid.useAndroidX=true"
        "-PdreamVersionName=${version}"
        "-PdreamVersionCode=${version_code}"
        "-PdreamKeepSymbols=${keep_symbols}"
        "-PdreamNdkDir=${CMAKE_ANDROID_NDK}"
        "-PdreamNdkVersion=${ndk_version}")
    add_custom_target(${name}_apk
        COMMAND ${CMAKE_COMMAND} -E env "ANDROID_HOME=$ENV{ANDROID_HOME}"
            ${gradle} --no-daemon --project-cache-dir "${output_dir}/gradle-cache"
            ${gradle_properties} assemble${variant}
        WORKING_DIRECTORY "${DreamEngine_SOURCE_DIR}/templates/android"
        COMMENT "Packaging ${name} as an APK in ${output_dir}/app/outputs/apk"
        USES_TERMINAL
        VERBATIM)
    add_dependencies(${name}_apk ${name})
    # An Android App Bundle, as Google Play takes (ADR 0048).
    add_custom_target(${name}_aab
        COMMAND ${CMAKE_COMMAND} -E env "ANDROID_HOME=$ENV{ANDROID_HOME}"
            ${gradle} --no-daemon --project-cache-dir "${output_dir}/gradle-cache"
            ${gradle_properties} ${needs_signing} bundle${variant}
        WORKING_DIRECTORY "${DreamEngine_SOURCE_DIR}/templates/android"
        COMMENT "Packaging ${name} as an Android App Bundle in ${output_dir}/app/outputs/bundle"
        USES_TERMINAL
        VERBATIM)
    add_dependencies(${name}_aab ${name})

    # The release (ADR 0048): the APK and the bundle, from one Gradle run, so two don't share its
    # folders at once, and the library's symbols, from before Gradle strips it.
    string(TOLOWER "${variant}" lower_variant)
    set(outputs "${output_dir}/app/outputs")
    set(apk "${outputs}/apk/${lower_variant}/app-${lower_variant}.apk")
    set(bundle "${outputs}/bundle/${lower_variant}/app-${lower_variant}.aab")
    add_custom_target(${name}_release
        COMMAND ${CMAKE_COMMAND} -E env "ANDROID_HOME=$ENV{ANDROID_HOME}"
            ${gradle} --no-daemon --project-cache-dir "${output_dir}/gradle-cache"
            ${gradle_properties} ${needs_signing} assemble${variant} bundle${variant}
        COMMAND ${CMAKE_COMMAND} "-DNAME=${name}" "-DVERSION=${version}" -DPLATFORM=android
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/${name}_release"
            "-DFILES=${apk}|${bundle}"
            "-DSYMBOLS=$<TARGET_FILE:${name}>"
            -P "${DreamEngine_SOURCE_DIR}/cmake/DreamRelease.cmake"
        WORKING_DIRECTORY "${DreamEngine_SOURCE_DIR}/templates/android"
        COMMENT "Releasing ${name} ${version} in ${CMAKE_CURRENT_BINARY_DIR}/${name}_release"
        USES_TERMINAL
        VERBATIM)
    add_dependencies(${name}_release ${name})
    if(icon_target)
        add_dependencies(${name}_apk ${icon_target})
        add_dependencies(${name}_aab ${icon_target})
        add_dependencies(${name}_release ${icon_target})
    endif()
endfunction()
