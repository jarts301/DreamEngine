# Checks the version find_package(DreamEngine) sees in an installed SDK, whose full version the
# install writes beside DreamEngineConfigVersion.cmake (docs/release-plan.md, section 2). Run with:
#
#   cmake -DOUTPUT=<folder> -P sdk_version_test.cmake

get_filename_component(source "${CMAKE_CURRENT_LIST_DIR}/../DreamEngineConfigVersion.cmake" ABSOLUTE)
file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}/cmake")
file(COPY "${source}" DESTINATION "${OUTPUT}/cmake")

# Whether an SDK at `installed` is compatible with find_package(DreamEngine <wanted>), and exact.
function(check installed wanted expect_compatible expect_exact)
    file(WRITE "${OUTPUT}/cmake/DreamEngineVersion.txt" "${installed}\n")
    set(PACKAGE_FIND_VERSION "${wanted}")
    string(REPLACE "." ";" parts "${wanted}")
    list(GET parts 0 PACKAGE_FIND_VERSION_MAJOR)
    list(GET parts 1 PACKAGE_FIND_VERSION_MINOR)
    set(PACKAGE_VERSION_COMPATIBLE "")
    set(PACKAGE_VERSION_EXACT FALSE)
    set(PACKAGE_VERSION_UNSUITABLE FALSE)
    include("${OUTPUT}/cmake/DreamEngineConfigVersion.cmake")
    if(NOT PACKAGE_VERSION STREQUAL installed)
        message(FATAL_ERROR "An SDK at ${installed} reports ${PACKAGE_VERSION}")
    endif()
    if(PACKAGE_VERSION_UNSUITABLE)
        message(FATAL_ERROR "An SDK at ${installed} is unsuitable")
    endif()
    if(NOT PACKAGE_VERSION_COMPATIBLE STREQUAL expect_compatible)
        message(FATAL_ERROR "An SDK at ${installed}, asked for ${wanted}: compatible is "
                            "'${PACKAGE_VERSION_COMPATIBLE}', expected ${expect_compatible}")
    endif()
    if(NOT PACKAGE_VERSION_EXACT STREQUAL expect_exact)
        message(FATAL_ERROR "An SDK at ${installed}, asked for ${wanted}: exact is "
                            "'${PACKAGE_VERSION_EXACT}', expected ${expect_exact}")
    endif()
endfunction()

# A beta is its line's version to find_package: 0.3.0-beta.2 is 0.3.0, as is 0.3 to CMake.
check(0.3.0-beta.2 0.3 TRUE TRUE)
check(0.3.0-beta.2 0.3.0 TRUE TRUE)
check(0.3.1-beta.4 0.3 TRUE FALSE)
check(0.3.1-beta.4 0.3.2 FALSE FALSE)
check(0.3.0-beta.2 0.2 FALSE FALSE)
check(0.3.0-beta.2 0.4 FALSE FALSE)
check(0.3.2 0.3 TRUE FALSE)
check(0.3.2 0.3.2 TRUE TRUE)
# From 1.0, any later minor of the same major.
check(1.4.0-beta.1 1.2 TRUE FALSE)
check(1.4.0-beta.1 2.0 FALSE FALSE)

# Without the file, as in a checkout, the line in CMakeLists.txt.
file(REMOVE "${OUTPUT}/cmake/DreamEngineVersion.txt")
file(WRITE "${OUTPUT}/CMakeLists.txt" "project(DreamEngine VERSION 0.5.0 LANGUAGES CXX)\n")
set(PACKAGE_FIND_VERSION 0.5)
set(PACKAGE_FIND_VERSION_MAJOR 0)
set(PACKAGE_FIND_VERSION_MINOR 5)
include("${OUTPUT}/cmake/DreamEngineConfigVersion.cmake")
if(NOT PACKAGE_VERSION STREQUAL "0.5.0" OR NOT PACKAGE_VERSION_COMPATIBLE)
    message(FATAL_ERROR "A checkout at 0.5.0 reports ${PACKAGE_VERSION}, compatible "
                        "'${PACKAGE_VERSION_COMPATIBLE}'")
endif()

message(STATUS "find_package sees an SDK's full version")
