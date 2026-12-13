# Makes a macOS game's .app (ADR 0085). Run with cmake -P by the <game>_package target:
#
#   cmake -DNAME=<game> -DAPP=<folder>/<Name>.app -DEXECUTABLE=<program> -DPACK=<dream_pack>
#         -DASSETS=<staged assets> -DIDENTIFIER=<bundle id> -DDISPLAY_NAME=<text>
#         -DVERSION=<version> -DMINIMUM_MACOS=<version> [-DVULKAN_LOADER=<libvulkan.1.dylib>]
#         [-DMOLTENVK=<libMoltenVK.dylib>] [-DSYMBOLS=<folder for the .dSYM>] [-DICON=<png>]
#         [-DINFO_PLISTS=<fragment>|<fragment>...] [-DENTITLEMENTS=<fragment>|<fragment>...]
#         [-DPRIVACY=<fragment>|<fragment>...] -P DreamMacPackage.cmake
#
# The .app, made again from nothing each time:
#
#   Contents/Info.plist
#   Contents/MacOS/<game>                           The program.
#   Contents/Resources/assets.pak                   The assets, and each bundle's <bundle>.pak.
#   Contents/Resources/AppIcon.icns                 ICON, at every size macOS shows (ADR 0086).
#   Contents/Resources/PrivacyInfo.xcprivacy        The privacy manifest, from PRIVACY (ADR 0109).
#   Contents/Frameworks/libvulkan.1.dylib           The Vulkan loader, which the vulkan module
#   Contents/Frameworks/libMoltenVK.dylib           loads, and MoltenVK, the driver it finds
#   Contents/Resources/vulkan/icd.d/MoltenVK_icd.json  through this file.
#
# With SYMBOLS, the program's debug information goes to SYMBOLS/<game>.dSYM, for reading crashes,
# and the program in the .app loses its debug map, which names the build's object files.
# Everything is signed for this Mac alone ("ad hoc"), which Apple silicon needs to run it;
# signing to hand it out, and notarizing, come with the release step of Phase 14.
#
# INFO_PLISTS and ENTITLEMENTS are game modules' fragments, from their macos folders (ADR 0106):
# keys added to Info.plist, and the entitlements the app is signed with. Signed ad hoc, the app
# can carry only entitlements that need no provisioning profile, such as the App Sandbox's; and
# with no team, $(PRODUCT_BUNDLE_IDENTIFIER) is the one variable a fragment may use. PRIVACY are
# the engine's and the modules' privacy manifest fragments, merged into the app's (ADR 0109).

include("${CMAKE_CURRENT_LIST_DIR}/DreamApplePlist.cmake")

foreach(required IN ITEMS NAME APP EXECUTABLE PACK ASSETS IDENTIFIER DISPLAY_NAME VERSION
        MINIMUM_MACOS)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "DreamMacPackage.cmake needs ${required}")
    endif()
endforeach()

set(contents "${APP}/Contents")
file(REMOVE_RECURSE "${APP}")
file(MAKE_DIRECTORY "${contents}/MacOS" "${contents}/Resources")

file(COPY_FILE "${EXECUTABLE}" "${contents}/MacOS/${NAME}")
execute_process(COMMAND "${PACK}" "${ASSETS}" "${contents}/Resources/assets.pak"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not pack ${ASSETS} into ${contents}/Resources/assets.pak")
endif()

# A game that draws with Vulkan carries the loader and MoltenVK.
if(DEFINED VULKAN_LOADER AND NOT VULKAN_LOADER STREQUAL "")
    if(NOT EXISTS "${VULKAN_LOADER}" OR NOT EXISTS "${MOLTENVK}")
        message(FATAL_ERROR "${NAME} draws with Vulkan, so its .app carries the Vulkan loader and "
            "MoltenVK, from the Vulkan SDK, which this build didn't find. Install it from "
            "https://vulkan.lunarg.com/sdk/home#mac, system-wide, or set VULKAN_SDK to its macOS "
            "folder, and configure again.")
    endif()
    file(MAKE_DIRECTORY "${contents}/Frameworks" "${contents}/Resources/vulkan/icd.d")
    # The files themselves, not the symbolic links the SDK names them by.
    file(REAL_PATH "${VULKAN_LOADER}" loader)
    file(REAL_PATH "${MOLTENVK}" moltenvk)
    # The SDK's are universal; only their arm64 code can run, on Apple silicon (ADR 0087).
    foreach(pair IN ITEMS "${loader}|libvulkan.1.dylib" "${moltenvk}|libMoltenVK.dylib")
        string(REPLACE "|" ";" pair "${pair}")
        list(GET pair 0 source)
        list(GET pair 1 copy)
        execute_process(COMMAND lipo -archs "${source}" OUTPUT_VARIABLE archs
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(archs STREQUAL "arm64")
            file(COPY_FILE "${source}" "${contents}/Frameworks/${copy}")
        elseif(archs MATCHES "(^| )arm64( |$)")
            execute_process(COMMAND lipo "${source}" -thin arm64
                -output "${contents}/Frameworks/${copy}" RESULT_VARIABLE result)
            if(NOT result EQUAL 0)
                message(FATAL_ERROR "Could not take the arm64 code from ${source}")
            endif()
        else()
            message(FATAL_ERROR "${source} has no arm64 code, only: ${archs}")
        endif()
    endforeach()
    # The loader looks for drivers in the app's Resources/vulkan/icd.d, before the system's, and
    # finds MoltenVK through this file's path, relative to the file.
    file(WRITE "${contents}/Resources/vulkan/icd.d/MoltenVK_icd.json" [=[{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "../../../Frameworks/libMoltenVK.dylib",
        "api_version": "1.4.0",
        "is_portability_driver": true
    }
}
]=])
endif()

# The icon: the PNG at each size an .iconset holds, from 16x16 to 512x512 at twice the density,
# made into one .icns by Apple's iconutil.
set(icon_entry "")
if(DEFINED ICON AND NOT ICON STREQUAL "")
    execute_process(COMMAND sips -g pixelWidth -g pixelHeight "${ICON}"
        OUTPUT_VARIABLE dimensions RESULT_VARIABLE result)
    if(NOT result EQUAL 0 OR NOT dimensions MATCHES "pixelWidth: ([0-9]+).*pixelHeight: ([0-9]+)")
        message(FATAL_ERROR "Could not read the image ${ICON}")
    endif()
    if(NOT CMAKE_MATCH_1 EQUAL CMAKE_MATCH_2 OR CMAKE_MATCH_1 LESS 1024)
        message(FATAL_ERROR "${NAME}'s icon ${ICON} is ${CMAKE_MATCH_1}x${CMAKE_MATCH_2}: it "
            "must be square, and at least 1024x1024, the largest size macOS shows it at")
    endif()
    get_filename_component(work "${APP}" DIRECTORY)
    set(iconset "${work}/${NAME}.iconset")
    file(REMOVE_RECURSE "${iconset}")
    file(MAKE_DIRECTORY "${iconset}")
    foreach(size IN ITEMS 16 32 128 256 512)
        math(EXPR double "${size} * 2")
        foreach(pair IN ITEMS "${size};icon_${size}x${size}.png"
                "${double};icon_${size}x${size}@2x.png")
            list(GET pair 0 pixels)
            list(GET pair 1 file)
            execute_process(COMMAND sips -s format png -z ${pixels} ${pixels} "${ICON}"
                --out "${iconset}/${file}" OUTPUT_QUIET RESULT_VARIABLE result)
            if(NOT result EQUAL 0)
                message(FATAL_ERROR "Could not make the ${pixels}x${pixels} icon from ${ICON}")
            endif()
        endforeach()
    endforeach()
    execute_process(COMMAND iconutil -c icns "${iconset}" -o "${contents}/Resources/AppIcon.icns"
        RESULT_VARIABLE result)
    file(REMOVE_RECURSE "${iconset}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not make ${contents}/Resources/AppIcon.icns from ${ICON}")
    endif()
    set(icon_entry "
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>")
endif()

# The display name and identifier, escaped for XML. Apple allows letters, digits, hyphens and
# periods in an identifier, so underscores, which Android allows, become hyphens.
string(REPLACE "&" "&amp;" display_name "${DISPLAY_NAME}")
string(REPLACE "<" "&lt;" display_name "${display_name}")
string(REPLACE ">" "&gt;" display_name "${display_name}")
string(REPLACE "_" "-" identifier "${IDENTIFIER}")
file(WRITE "${contents}/Info.plist" "<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>${display_name}</string>
    <key>CFBundleExecutable</key>
    <string>${NAME}</string>${icon_entry}
    <key>CFBundleIdentifier</key>
    <string>${identifier}</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>${display_name}</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>${VERSION}</string>
    <key>CFBundleVersion</key>
    <string>${VERSION}</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.games</string>
    <key>LSMinimumSystemVersion</key>
    <string>${MINIMUM_MACOS}</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSSupportsAutomaticGraphicsSwitching</key>
    <true/>
</dict>
</plist>
")
string(REPLACE "|" ";" info_plists "${INFO_PLISTS}")
dream_apple_merge_plist("${contents}/Info.plist" add info_keys FRAGMENTS ${info_plists})
string(REPLACE "|" ";" privacy_fragments "${PRIVACY}")
dream_apple_privacy_manifest("${contents}/Resources/PrivacyInfo.xcprivacy"
    FRAGMENTS ${privacy_fragments})

if(DEFINED SYMBOLS AND NOT SYMBOLS STREQUAL "")
    file(REMOVE_RECURSE "${SYMBOLS}/${NAME}.dSYM")
    file(MAKE_DIRECTORY "${SYMBOLS}")
    execute_process(COMMAND dsymutil "${EXECUTABLE}" -o "${SYMBOLS}/${NAME}.dSYM"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not gather ${NAME}'s symbols into ${SYMBOLS}/${NAME}.dSYM")
    endif()
    execute_process(COMMAND strip -S "${contents}/MacOS/${NAME}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not strip ${contents}/MacOS/${NAME}")
    endif()
endif()

# The modules' entitlements, for the app's own signature.
set(entitlements_file "${APP}.entitlements")
file(REMOVE "${entitlements_file}")
string(REPLACE "|" ";" entitlement_fragments "${ENTITLEMENTS}")
dream_apple_merge_plist("${entitlements_file}" add entitlement_keys
    FRAGMENTS ${entitlement_fragments} SUBSTITUTE "PRODUCT_BUNDLE_IDENTIFIER=${identifier}")

# The libraries first, then the app, whose signature covers them.
file(GLOB frameworks "${contents}/Frameworks/*.dylib")
foreach(signed IN LISTS frameworks ITEMS "${APP}")
    set(entitlement_arguments "")
    if(signed STREQUAL APP AND EXISTS "${entitlements_file}")
        set(entitlement_arguments --entitlements "${entitlements_file}")
    endif()
    execute_process(COMMAND codesign --force --sign - --timestamp=none ${entitlement_arguments}
        "${signed}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not sign ${signed}")
    endif()
endforeach()
file(REMOVE "${entitlements_file}")
execute_process(COMMAND codesign --verify --strict "${APP}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${APP}'s signature doesn't hold")
endif()
message(STATUS "Packaged ${APP}")
