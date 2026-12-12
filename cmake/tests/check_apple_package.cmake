# Checks a Mac game's .app for what its game modules declare (ADR 0106): a key their Info.plist
# fragments add, an entitlement it is signed with, and a line its program logs. Run by CTest:
#
#   cmake -DAPP=<folder>/<Name>.app -DNAME=<program> -DKEY=<Info.plist key> -DVALUE=<its value>
#         -DENTITLEMENT=<key> -DLOG=<regex> -P check_apple_package.cmake

foreach(required IN ITEMS APP NAME KEY VALUE ENTITLEMENT LOG)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "check_apple_package.cmake needs ${required}")
    endif()
endforeach()
if(NOT IS_DIRECTORY "${APP}")
    message(FATAL_ERROR "There is no ${APP}: build its _package target")
endif()

execute_process(COMMAND plutil -extract "${KEY}" raw -o - "${APP}/Contents/Info.plist"
    OUTPUT_VARIABLE value OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE result)
if(NOT result EQUAL 0 OR NOT value STREQUAL VALUE)
    message(FATAL_ERROR "Info.plist's ${KEY} is '${value}', not '${VALUE}'")
endif()

execute_process(COMMAND codesign -d --entitlements - --xml "${APP}"
    OUTPUT_VARIABLE entitlements ERROR_QUIET RESULT_VARIABLE result)
string(FIND "${entitlements}" "<key>${ENTITLEMENT}</key>" found)
if(NOT result EQUAL 0 OR found EQUAL -1)
    message(FATAL_ERROR "${APP} isn't signed with the entitlement ${ENTITLEMENT}: ${entitlements}")
endif()

execute_process(COMMAND "${APP}/Contents/MacOS/${NAME}"
    OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
if(NOT result EQUAL 0 OR NOT output MATCHES "${LOG}")
    message(FATAL_ERROR "${NAME} in the .app ended with ${result}, without '${LOG}':\n${output}")
endif()
message(STATUS "${APP} carries its modules' Info.plist key and entitlement")
