# Tests DreamApplePlist.cmake, which merges modules' Info.plist, entitlements and privacy manifest
# fragments into Mac and iPhone packages (ADR 0106, 0109). Run on a Mac with: cmake -DOUTPUT=<folder> -P
# apple_plist_test.cmake
#
# A conflict stops CMake, so each rejected case runs this script again in a child process with
# DREAM_TEST_MERGE set.

include("${CMAKE_CURRENT_LIST_DIR}/../DreamApplePlist.cmake")

if(DEFINED DREAM_TEST_PRIVACY)
    string(REPLACE "|" ";" fragments "${DREAM_TEST_FRAGMENTS}")
    dream_apple_privacy_manifest("${DREAM_TEST_PRIVACY}" FRAGMENTS ${fragments})
    return()
endif()

if(DEFINED DREAM_TEST_MERGE)
    string(REPLACE "|" ";" fragments "${DREAM_TEST_FRAGMENTS}")
    dream_apple_merge_plist("${DREAM_TEST_MERGE}" "${DREAM_TEST_MODE}" unused
        FRAGMENTS ${fragments} SUBSTITUTE "PRODUCT_BUNDLE_IDENTIFIER=org.example.game")
    return()
endif()

file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")

function(write_plist name body)
    file(WRITE "${OUTPUT}/${name}.plist" "<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
${body}
</dict>
</plist>
")
endfunction()

function(expect_value file key expected)
    execute_process(COMMAND plutil -extract "${key}" raw -o - "${file}"
        OUTPUT_VARIABLE actual OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "${key}: got '${actual}', expected '${expected}'")
    endif()
endfunction()

function(expect_rejected description target mode fragments expected_message)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DDREAM_TEST_MERGE=${target}"
        "-DDREAM_TEST_MODE=${mode}" "-DDREAM_TEST_FRAGMENTS=${fragments}"
        -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
        RESULT_VARIABLE result ERROR_VARIABLE error)
    string(REGEX REPLACE "[ \n]+" " " error "${error}")
    if(result EQUAL 0)
        message(FATAL_ERROR "${description} was accepted")
    endif()
    if(NOT error MATCHES "${expected_message}")
        message(FATAL_ERROR "${description} failed without '${expected_message}': ${error}")
    endif()
endfunction()

write_plist(base "    <key>CFBundleIdentifier</key>
    <string>org.example.game</string>")
write_plist(first "    <key>Greeting</key>
    <string>Hello</string>
    <key>Schemes</key>
    <array><string>one</string><string>two</string></array>
    <key>Transport</key>
    <dict><key>First</key><true/></dict>
    <key>Group</key>
    <string>$(PRODUCT_BUNDLE_IDENTIFIER).shared</string>")
write_plist(second "    <key>Greeting</key>
    <string>Hello</string>
    <key>Schemes</key>
    <array><string>two</string><string>three</string></array>
    <key>Transport</key>
    <dict><key>Second</key><integer>2</integer></dict>")
write_plist(other_greeting "    <key>Greeting</key>
    <string>Goodbye</string>")
write_plist(identifier "    <key>CFBundleIdentifier</key>
    <string>org.example.other</string>")
write_plist(unknown "    <key>Group</key>
    <string>$(AppIdentifierPrefix)group</string>")

# Fragments merge with each other and into the target: equal values once, arrays as their union,
# dictionaries key by key, and variables filled in.
file(COPY_FILE "${OUTPUT}/base.plist" "${OUTPUT}/merged.plist")
dream_apple_merge_plist("${OUTPUT}/merged.plist" add keys
    FRAGMENTS "${OUTPUT}/first.plist" "${OUTPUT}/second.plist"
    SUBSTITUTE "PRODUCT_BUNDLE_IDENTIFIER=org.example.game")
expect_value("${OUTPUT}/merged.plist" CFBundleIdentifier "org.example.game")
expect_value("${OUTPUT}/merged.plist" Greeting "Hello")
expect_value("${OUTPUT}/merged.plist" Schemes.2 "three")
expect_value("${OUTPUT}/merged.plist" Transport.First "true")
expect_value("${OUTPUT}/merged.plist" Transport.Second "2")
expect_value("${OUTPUT}/merged.plist" Group "org.example.game.shared")
list(SORT keys)
if(NOT keys STREQUAL "Greeting;Group;Schemes;Transport")
    message(FATAL_ERROR "The keys set were '${keys}'")
endif()

# Replacing, as an iPhone's entitlements do over its profile's.
file(COPY_FILE "${OUTPUT}/base.plist" "${OUTPUT}/replaced.plist")
dream_apple_merge_plist("${OUTPUT}/replaced.plist" replace unused
    FRAGMENTS "${OUTPUT}/identifier.plist")
expect_value("${OUTPUT}/replaced.plist" CFBundleIdentifier "org.example.other")

# Without fragments, a missing target isn't made.
dream_apple_merge_plist("${OUTPUT}/none.plist" add unused)
if(EXISTS "${OUTPUT}/none.plist")
    message(FATAL_ERROR "Merging no fragments made a file")
endif()

expect_rejected("Two modules setting one key to different values" "${OUTPUT}/merged.plist" add
    "${OUTPUT}/first.plist|${OUTPUT}/other_greeting.plist" "sets Greeting to \"Goodbye\"")
expect_rejected("A module changing a key the engine sets" "${OUTPUT}/merged.plist" add
    "${OUTPUT}/identifier.plist" "which the engine's packaging sets")
expect_rejected("A variable the build doesn't know" "${OUTPUT}/merged.plist" add
    "${OUTPUT}/unknown.plist" "uses \\$\\(AppIdentifierPrefix\\)")

# Privacy manifests (ADR 0109): entries for one API or data type become one, and tracking is on
# if any fragment turns it on.
write_plist(engine_privacy "    <key>NSPrivacyAccessedAPITypes</key>
    <array>
        <dict><key>NSPrivacyAccessedAPIType</key><string>NSPrivacyAccessedAPICategoryFileTimestamp</string>
            <key>NSPrivacyAccessedAPITypeReasons</key><array><string>C617.1</string></array></dict>
    </array>")
write_plist(ads_privacy "    <key>NSPrivacyTracking</key>
    <true/>
    <key>NSPrivacyTrackingDomains</key>
    <array><string>ads.example.com</string></array>
    <key>NSPrivacyAccessedAPITypes</key>
    <array>
        <dict><key>NSPrivacyAccessedAPIType</key><string>NSPrivacyAccessedAPICategoryFileTimestamp</string>
            <key>NSPrivacyAccessedAPITypeReasons</key><array><string>3B52.1</string></array></dict>
        <dict><key>NSPrivacyAccessedAPIType</key><string>NSPrivacyAccessedAPICategoryUserDefaults</string>
            <key>NSPrivacyAccessedAPITypeReasons</key><array><string>CA92.1</string></array></dict>
    </array>
    <key>NSPrivacyCollectedDataTypes</key>
    <array>
        <dict><key>NSPrivacyCollectedDataType</key><string>NSPrivacyCollectedDataTypeDeviceID</string>
            <key>NSPrivacyCollectedDataTypeLinked</key><false/>
            <key>NSPrivacyCollectedDataTypeTracking</key><true/>
            <key>NSPrivacyCollectedDataTypePurposes</key>
            <array><string>NSPrivacyCollectedDataTypePurposeThirdPartyAdvertising</string></array></dict>
    </array>")
write_plist(analytics_privacy "    <key>NSPrivacyTracking</key>
    <false/>
    <key>NSPrivacyCollectedDataTypes</key>
    <array>
        <dict><key>NSPrivacyCollectedDataType</key><string>NSPrivacyCollectedDataTypeDeviceID</string>
            <key>NSPrivacyCollectedDataTypeLinked</key><false/>
            <key>NSPrivacyCollectedDataTypeTracking</key><false/>
            <key>NSPrivacyCollectedDataTypePurposes</key>
            <array><string>NSPrivacyCollectedDataTypePurposeAnalytics</string></array></dict>
    </array>")
write_plist(misspelt_privacy "    <key>NSPrivacyTrackingDomain</key>
    <array><string>ads.example.com</string></array>")

dream_apple_privacy_manifest("${OUTPUT}/PrivacyInfo.xcprivacy" FRAGMENTS
    "${OUTPUT}/engine_privacy.plist" "${OUTPUT}/ads_privacy.plist"
    "${OUTPUT}/analytics_privacy.plist")
set(manifest "${OUTPUT}/PrivacyInfo.xcprivacy")
expect_value("${manifest}" NSPrivacyTracking "true")
expect_value("${manifest}" NSPrivacyTrackingDomains.0 "ads.example.com")
expect_value("${manifest}" NSPrivacyAccessedAPITypes.0.NSPrivacyAccessedAPIType
    "NSPrivacyAccessedAPICategoryFileTimestamp")
expect_value("${manifest}" NSPrivacyAccessedAPITypes.0.NSPrivacyAccessedAPITypeReasons.0 "C617.1")
expect_value("${manifest}" NSPrivacyAccessedAPITypes.0.NSPrivacyAccessedAPITypeReasons.1 "3B52.1")
expect_value("${manifest}" NSPrivacyAccessedAPITypes.1.NSPrivacyAccessedAPIType
    "NSPrivacyAccessedAPICategoryUserDefaults")
expect_value("${manifest}" NSPrivacyCollectedDataTypes.0.NSPrivacyCollectedDataTypeTracking "true")
expect_value("${manifest}" NSPrivacyCollectedDataTypes.0.NSPrivacyCollectedDataTypePurposes.1
    "NSPrivacyCollectedDataTypePurposeAnalytics")
execute_process(COMMAND plutil -extract NSPrivacyAccessedAPITypes.2 raw -o - "${manifest}"
    RESULT_VARIABLE found OUTPUT_QUIET ERROR_QUIET)
if(found EQUAL 0)
    message(FATAL_ERROR "The privacy manifest has an API type twice")
endif()
execute_process(COMMAND plutil -extract NSPrivacyCollectedDataTypes.1 raw -o - "${manifest}"
    RESULT_VARIABLE found OUTPUT_QUIET ERROR_QUIET)
if(found EQUAL 0)
    message(FATAL_ERROR "The privacy manifest has a data type twice")
endif()

# With no fragments, a manifest that declares nothing.
dream_apple_privacy_manifest("${OUTPUT}/empty.xcprivacy")
expect_value("${OUTPUT}/empty.xcprivacy" NSPrivacyTracking "false")
execute_process(COMMAND plutil -extract NSPrivacyCollectedDataTypes raw -o -
    "${OUTPUT}/empty.xcprivacy" OUTPUT_VARIABLE count OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT count STREQUAL "0")
    message(FATAL_ERROR "An empty privacy manifest lists ${count} data types")
endif()

execute_process(COMMAND "${CMAKE_COMMAND}" "-DDREAM_TEST_PRIVACY=${OUTPUT}/misspelt.xcprivacy"
    "-DDREAM_TEST_FRAGMENTS=${OUTPUT}/misspelt_privacy.plist"
    -P "${CMAKE_CURRENT_LIST_FILE}" RESULT_VARIABLE result ERROR_VARIABLE error)
if(result EQUAL 0 OR NOT error MATCHES "NSPrivacyTrackingDomain,")
    message(FATAL_ERROR "A misspelt privacy key was accepted: ${error}")
endif()
