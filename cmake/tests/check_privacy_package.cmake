# Checks a packaged Mac game for what ADR 0109 gives it: a privacy manifest declaring what its
# modules collect and the APIs they call, and crash reports kept in the player's data folder when
# the app is started from /, as Finder starts it. Run by CTest:
#
#   cmake -DAPP=<folder>/<Name>.app -DNAME=<program> -DORGANIZATION=<app.organization>
#         -DAPPLICATION=<app.name> -DDECLARED=<type>|<type>... -P check_privacy_package.cmake

foreach(required IN ITEMS APP NAME ORGANIZATION APPLICATION DECLARED)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "check_privacy_package.cmake needs ${required}")
    endif()
endforeach()
if(NOT IS_DIRECTORY "${APP}")
    message(FATAL_ERROR "There is no ${APP}: build its _package target")
endif()

set(manifest "${APP}/Contents/Resources/PrivacyInfo.xcprivacy")
execute_process(COMMAND plutil -convert json -o - "${manifest}"
    OUTPUT_VARIABLE json RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${APP} has no readable privacy manifest: ${error}")
endif()
string(REPLACE "|" ";" declared "${DECLARED}")
foreach(type IN LISTS declared)
    string(FIND "${json}" "\"${type}\"" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "The privacy manifest doesn't declare ${type}: ${json}")
    endif()
endforeach()
string(JSON tracking GET "${json}" NSPrivacyTracking)
if(tracking)
    message(FATAL_ERROR "The privacy manifest says the game tracks the player")
endif()

execute_process(COMMAND codesign --verify --strict "${APP}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${APP}'s signature doesn't cover its privacy manifest")
endif()

set(folder "$ENV{HOME}/Library/Application Support/${ORGANIZATION}/${APPLICATION}/crash_reports")
file(REMOVE_RECURSE "${folder}")
execute_process(COMMAND "${APP}/Contents/MacOS/${NAME}" WORKING_DIRECTORY /
    OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${NAME} in the .app ended with ${result}:\n${output}")
endif()
string(FIND "${output}" "Crash reports are kept in '${folder}'" found)
if(found EQUAL -1 OR NOT IS_DIRECTORY "${folder}")
    message(FATAL_ERROR "Started from /, ${NAME} didn't keep crash reports in ${folder}:\n${output}")
endif()
message(STATUS "${APP} declares ${DECLARED}, and keeps crash reports in ${folder}")
