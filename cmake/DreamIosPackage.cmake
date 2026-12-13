# Makes an iOS game's .app, and from it an .ipa (ADR 0088). Run with cmake -P by the <game>_package
# target:
#
#   cmake -DNAME=<game> -DAPP=<folder>/<Name>.app -DEXECUTABLE=<program> -DASSETS=<staged assets>
#         -DIDENTIFIER=<bundle id> -DDISPLAY_NAME=<text> -DVERSION=<version>
#         -DMINIMUM_IOS=<version> -DSDK=<iphoneos|iphonesimulator>
#         [-DICON=<png>] [-DORIENTATION=<any|landscape|portrait>]
#         [-DSYMBOLS=<folder for the .dSYM>] [-DIPA=<file>]
#         [-DSIGNING_IDENTITY=<identity>] [-DPROVISIONING_PROFILE=<.mobileprovision>]
#         [-DINFO_PLISTS=<fragment>|<fragment>...] [-DENTITLEMENTS=<fragment>|<fragment>...]
#         [-DPRIVACY=<fragment>|<fragment>...] -P DreamIosPackage.cmake
#
# The .app, made again from nothing each time, flat as iOS wants it:
#
#   Info.plist
#   <game>                      The program, with MoltenVK linked in.
#   assets/                     The staged assets, as an APK carries them: dream_pack, which makes
#                               assets.pak, runs only on the machine it is built for.
#   Assets.car, AppIcon*.png    ICON, compiled by Xcode's actool.
#   PrivacyInfo.xcprivacy       The privacy manifest, from PRIVACY (ADR 0109).
#   embedded.mobileprovision    PROVISIONING_PROFILE, for an iPhone.
#
# Signing: for the Simulator, ad hoc. For an iPhone, with SIGNING_IDENTITY, a certificate in the
# keychain such as "Apple Development: Jane Doe (AB12CD34EF)", and PROVISIONING_PROFILE, which
# names the devices it runs on and the entitlements it is signed with. Both come from settings
# outside the repository: DREAM_IOS_SIGNING_IDENTITY and DREAM_IOS_PROVISIONING_PROFILE. Without
# them an iPhone build is signed ad hoc, which no iPhone installs.
#
# INFO_PLISTS and ENTITLEMENTS are game modules' fragments, from their ios folders (ADR 0106): keys
# added to Info.plist, and entitlements. An iPhone's signature carries its profile's entitlements,
# with the modules' in place of the profile's for the same keys; each must be one the profile
# allows, which is what Apple's developer site grants the app's identifier. Fragments may use
# $(AppIdentifierPrefix) and $(TeamIdentifierPrefix), the team's identifier and a period, and
# $(PRODUCT_BUNDLE_IDENTIFIER). The Simulator enforces no entitlements, so its apps carry none.
# PRIVACY are the engine's and the modules' privacy manifest fragments, merged into the app's
# (ADR 0109).

include("${CMAKE_CURRENT_LIST_DIR}/DreamApplePlist.cmake")

foreach(required IN ITEMS NAME APP EXECUTABLE ASSETS IDENTIFIER DISPLAY_NAME VERSION
        MINIMUM_IOS SDK)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "DreamIosPackage.cmake needs ${required}")
    endif()
endforeach()

get_filename_component(work "${APP}" DIRECTORY)
file(REMOVE_RECURSE "${APP}")
file(MAKE_DIRECTORY "${APP}")

file(COPY_FILE "${EXECUTABLE}" "${APP}/${NAME}")
execute_process(COMMAND ditto "${ASSETS}" "${APP}/assets" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not copy ${ASSETS} into ${APP}/assets")
endif()

if(SDK STREQUAL "iphonesimulator")
    set(platform_name iPhoneSimulator)
else()
    set(platform_name iPhoneOS)
endif()

# The icon: an asset catalog with the one 1024x1024 image Xcode 14 and later need, which actool
# makes into every size, and whose Info.plist entries it writes apart, for merging below.
set(icon_plist "")
if(DEFINED ICON AND NOT ICON STREQUAL "")
    execute_process(COMMAND sips -g pixelWidth -g pixelHeight "${ICON}"
        OUTPUT_VARIABLE dimensions RESULT_VARIABLE result)
    if(NOT result EQUAL 0 OR NOT dimensions MATCHES "pixelWidth: ([0-9]+).*pixelHeight: ([0-9]+)")
        message(FATAL_ERROR "Could not read the image ${ICON}")
    endif()
    if(NOT CMAKE_MATCH_1 EQUAL CMAKE_MATCH_2 OR CMAKE_MATCH_1 LESS 1024)
        message(FATAL_ERROR "${NAME}'s icon ${ICON} is ${CMAKE_MATCH_1}x${CMAKE_MATCH_2}: it "
            "must be square, and at least 1024x1024, the size the App Store shows it at")
    endif()
    set(catalog "${work}/${NAME}.xcassets")
    file(REMOVE_RECURSE "${catalog}")
    file(MAKE_DIRECTORY "${catalog}/AppIcon.appiconset")
    # iOS icons have no transparency: the App Store refuses one with an alpha channel.
    execute_process(COMMAND sips -s format jpeg -s formatOptions best "${ICON}"
        --out "${work}/${NAME}_icon.jpg" OUTPUT_QUIET RESULT_VARIABLE result)
    execute_process(COMMAND sips -s format png -z 1024 1024 "${work}/${NAME}_icon.jpg"
        --out "${catalog}/AppIcon.appiconset/icon.png" OUTPUT_QUIET RESULT_VARIABLE result2)
    file(REMOVE "${work}/${NAME}_icon.jpg")
    if(NOT result EQUAL 0 OR NOT result2 EQUAL 0)
        message(FATAL_ERROR "Could not make the 1024x1024 icon from ${ICON}")
    endif()
    file(WRITE "${catalog}/Contents.json" [=[{ "info": { "author": "xcode", "version": 1 } }
]=])
    file(WRITE "${catalog}/AppIcon.appiconset/Contents.json" [=[{
  "images": [
    {
      "filename": "icon.png", "idiom": "universal", "platform": "ios", "size": "1024x1024"
    }
  ],
  "info": { "author": "xcode", "version": 1 }
}
]=])
    set(icon_plist "${work}/${NAME}_icon.plist")
    execute_process(COMMAND xcrun actool "${catalog}" --compile "${APP}" --platform "${SDK}"
        --minimum-deployment-target "${MINIMUM_IOS}" --target-device iphone --target-device ipad
        --app-icon AppIcon --output-partial-info-plist "${icon_plist}"
        --output-format human-readable-text
        OUTPUT_VARIABLE actool_output ERROR_VARIABLE actool_output RESULT_VARIABLE result)
    file(REMOVE_RECURSE "${catalog}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "actool could not compile ${NAME}'s icon:\n${actool_output}")
    endif()
endif()

# The ways up the game may be shown (ADR 0089), as the runtime tells SDL. iPads always list
# portrait upside down with portrait.
set(landscape "        <string>UIInterfaceOrientationLandscapeLeft</string>
        <string>UIInterfaceOrientationLandscapeRight</string>")
if(ORIENTATION STREQUAL "landscape")
    set(phone_orientations "${landscape}")
    set(tablet_orientations "${landscape}")
elseif(ORIENTATION STREQUAL "portrait")
    set(phone_orientations "        <string>UIInterfaceOrientationPortrait</string>")
    set(tablet_orientations "${phone_orientations}
        <string>UIInterfaceOrientationPortraitUpsideDown</string>")
else()
    set(phone_orientations "${landscape}
        <string>UIInterfaceOrientationPortrait</string>")
    set(tablet_orientations "${phone_orientations}
        <string>UIInterfaceOrientationPortraitUpsideDown</string>")
endif()

# The display name and identifier, escaped for XML. Apple allows letters, digits, hyphens and
# periods in an identifier, so underscores, which Android allows, become hyphens.
string(REPLACE "&" "&amp;" display_name "${DISPLAY_NAME}")
string(REPLACE "<" "&lt;" display_name "${display_name}")
string(REPLACE ">" "&gt;" display_name "${display_name}")
string(REPLACE "_" "-" identifier "${IDENTIFIER}")
# UILaunchScreen, even empty, tells iOS the game draws at every screen's own size; without it, iOS
# shows it at an old iPhone's size, with black bars. CADisableMinimumFrameDurationOnPhone lets games
# draw at 120 Hz on iPhones with ProMotion, which iOS holds to 60 otherwise (ADR 0107).
file(WRITE "${APP}/Info.plist" "<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
    <key>CADisableMinimumFrameDurationOnPhone</key>
    <true/>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>${display_name}</string>
    <key>CFBundleExecutable</key>
    <string>${NAME}</string>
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
    <key>CFBundleSupportedPlatforms</key>
    <array>
        <string>${platform_name}</string>
    </array>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.games</string>
    <key>LSRequiresIPhoneOS</key>
    <true/>
    <key>MinimumOSVersion</key>
    <string>${MINIMUM_IOS}</string>
    <key>UIDeviceFamily</key>
    <array>
        <integer>1</integer>
        <integer>2</integer>
    </array>
    <key>UILaunchScreen</key>
    <dict/>
    <key>UIRequiredDeviceCapabilities</key>
    <array>
        <string>arm64</string>
        <string>metal</string>
    </array>
    <key>UIRequiresFullScreen</key>
    <true/>
    <key>UIStatusBarHidden</key>
    <true/>
    <key>UISupportedInterfaceOrientations</key>
    <array>
${phone_orientations}
    </array>
    <key>UISupportedInterfaceOrientations~ipad</key>
    <array>
${tablet_orientations}
    </array>
</dict>
</plist>
")
if(icon_plist)
    execute_process(COMMAND /usr/libexec/PlistBuddy -c "Merge ${icon_plist}" "${APP}/Info.plist"
        OUTPUT_QUIET RESULT_VARIABLE result)
    file(REMOVE "${icon_plist}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not add the icon's entries to ${APP}/Info.plist")
    endif()
endif()
string(REPLACE "|" ";" info_plists "${INFO_PLISTS}")
dream_apple_merge_plist("${APP}/Info.plist" add info_keys FRAGMENTS ${info_plists})
string(REPLACE "|" ";" privacy_fragments "${PRIVACY}")
dream_apple_privacy_manifest("${APP}/PrivacyInfo.xcprivacy" FRAGMENTS ${privacy_fragments})
string(REPLACE "|" ";" entitlement_fragments "${ENTITLEMENTS}")

if(DEFINED SYMBOLS AND NOT SYMBOLS STREQUAL "")
    file(REMOVE_RECURSE "${SYMBOLS}/${NAME}.dSYM")
    file(MAKE_DIRECTORY "${SYMBOLS}")
    execute_process(COMMAND dsymutil "${EXECUTABLE}" -o "${SYMBOLS}/${NAME}.dSYM"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not gather ${NAME}'s symbols into ${SYMBOLS}/${NAME}.dSYM")
    endif()
    execute_process(COMMAND strip -S "${APP}/${NAME}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not strip ${APP}/${NAME}")
    endif()
endif()

# Signing. An iPhone's signature carries the profile's entitlements, among them the team's
# application identifier, which must match IDENTIFIER.
set(sign_arguments --force --timestamp=none)
if(SDK STREQUAL "iphoneos" AND DEFINED SIGNING_IDENTITY AND NOT SIGNING_IDENTITY STREQUAL "")
    if(NOT EXISTS "${PROVISIONING_PROFILE}")
        message(FATAL_ERROR "Signing ${NAME} for an iPhone needs a provisioning profile too: set "
            "DREAM_IOS_PROVISIONING_PROFILE to a .mobileprovision file that names ${identifier}")
    endif()
    file(COPY_FILE "${PROVISIONING_PROFILE}" "${APP}/embedded.mobileprovision")
    execute_process(COMMAND security cms -D -i "${PROVISIONING_PROFILE}"
        OUTPUT_FILE "${work}/${NAME}_profile.plist" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not read the provisioning profile ${PROVISIONING_PROFILE}")
    endif()
    execute_process(COMMAND /usr/libexec/PlistBuddy -x -c "Print :Entitlements"
        "${work}/${NAME}_profile.plist"
        OUTPUT_FILE "${work}/${NAME}.entitlements" RESULT_VARIABLE result)
    file(REMOVE "${work}/${NAME}_profile.plist")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "The provisioning profile ${PROVISIONING_PROFILE} has no entitlements")
    endif()
    if(entitlement_fragments)
        execute_process(COMMAND /usr/libexec/PlistBuddy -c "Print :com.apple.developer.team-identifier"
            "${work}/${NAME}.entitlements" OUTPUT_VARIABLE team OUTPUT_STRIP_TRAILING_WHITESPACE)
        # What the profile allows, before the modules' entitlements take the place of its own.
        file(COPY_FILE "${work}/${NAME}.entitlements" "${work}/${NAME}_allowed.entitlements")
        dream_apple_merge_plist("${work}/${NAME}.entitlements" replace entitlement_keys
            FRAGMENTS ${entitlement_fragments}
            SUBSTITUTE "AppIdentifierPrefix=${team}." "TeamIdentifierPrefix=${team}."
                       "PRODUCT_BUNDLE_IDENTIFIER=${identifier}")
        foreach(key IN LISTS entitlement_keys)
            execute_process(COMMAND /usr/libexec/PlistBuddy -c "Print :${key}"
                "${work}/${NAME}_allowed.entitlements" OUTPUT_QUIET ERROR_QUIET
                RESULT_VARIABLE allowed)
            if(NOT allowed EQUAL 0)
                file(REMOVE "${work}/${NAME}_allowed.entitlements" "${work}/${NAME}.entitlements")
                message(FATAL_ERROR "A module of ${NAME} needs the entitlement ${key}, which the "
                    "provisioning profile ${PROVISIONING_PROFILE} doesn't allow: turn its "
                    "capability on for ${identifier} on Apple's developer site, and make the "
                    "profile again")
            endif()
        endforeach()
        file(REMOVE "${work}/${NAME}_allowed.entitlements")
    endif()
    list(APPEND sign_arguments --sign "${SIGNING_IDENTITY}"
        --entitlements "${work}/${NAME}.entitlements")
else()
    if(SDK STREQUAL "iphoneos")
        message(WARNING "${NAME} is signed ad hoc, which no iPhone installs: set "
            "DREAM_IOS_SIGNING_IDENTITY and DREAM_IOS_PROVISIONING_PROFILE (ADR 0088)")
    endif()
    list(APPEND sign_arguments --sign -)
    if(entitlement_fragments AND SDK STREQUAL "iphonesimulator")
        message(STATUS "${NAME}'s modules' entitlements aren't signed into the Simulator's app, "
                       "which enforces none")
    endif()
endif()
execute_process(COMMAND codesign ${sign_arguments} "${APP}" RESULT_VARIABLE result)
file(REMOVE "${work}/${NAME}.entitlements")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not sign ${APP}")
endif()
execute_process(COMMAND codesign --verify --strict "${APP}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${APP}'s signature doesn't hold")
endif()
message(STATUS "Packaged ${APP}")

# The .ipa: the app inside a Payload folder, zipped, as Apple's tools and stores take it.
if(DEFINED IPA AND NOT IPA STREQUAL "")
    get_filename_component(ipa_dir "${IPA}" DIRECTORY)
    get_filename_component(app_name "${APP}" NAME)
    set(payload "${ipa_dir}/payload")
    file(REMOVE_RECURSE "${payload}" "${IPA}")
    file(MAKE_DIRECTORY "${payload}/Payload")
    execute_process(COMMAND ditto "${APP}" "${payload}/Payload/${app_name}" RESULT_VARIABLE result)
    if(result EQUAL 0)
        execute_process(COMMAND ditto -c -k "${payload}" "${IPA}" RESULT_VARIABLE result)
    endif()
    file(REMOVE_RECURSE "${payload}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not make ${IPA}")
    endif()
    message(STATUS "Packaged ${IPA}")
endif()
