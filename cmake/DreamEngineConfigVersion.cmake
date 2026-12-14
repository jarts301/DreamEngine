# The version find_package(DreamEngine <version>) checks. An installed SDK's is its full version,
# such as 0.3.0-beta.2, which the install wrote beside this file; a checkout's is the line in the
# engine's CMakeLists.txt. While the engine is at 0.x, each minor version may break games, so only
# the same minor version matches; from 1.0, any later version with the same major number does. A
# beta matches as the version it leads to: 0.3.0-beta.2 as 0.3.0.

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/DreamEngineVersion.txt")
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/DreamEngineVersion.txt" PACKAGE_VERSION LIMIT_COUNT 1)
else()
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../CMakeLists.txt" _dream_project_line
        REGEX "^project\\(DreamEngine VERSION [0-9]+\\.[0-9]+\\.[0-9]+")
    string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" PACKAGE_VERSION "${_dream_project_line}")
    unset(_dream_project_line)
endif()

# The numbers alone, which the checks below compare.
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" _dream_numbers "${PACKAGE_VERSION}")
if(NOT _dream_numbers)
    set(PACKAGE_VERSION_UNSUITABLE TRUE)
    return()
endif()

set(PACKAGE_VERSION_COMPATIBLE FALSE)
if(NOT PACKAGE_FIND_VERSION)
    set(PACKAGE_VERSION_COMPATIBLE TRUE)
else()
    string(REPLACE "." ";" _dream_have "${_dream_numbers}")
    list(GET _dream_have 0 _dream_have_major)
    list(GET _dream_have 1 _dream_have_minor)
    if(_dream_numbers VERSION_GREATER_EQUAL PACKAGE_FIND_VERSION AND
       _dream_have_major EQUAL PACKAGE_FIND_VERSION_MAJOR)
        if(_dream_have_major GREATER 0 OR _dream_have_minor EQUAL PACKAGE_FIND_VERSION_MINOR)
            set(PACKAGE_VERSION_COMPATIBLE TRUE)
        endif()
    endif()
    unset(_dream_have)
    unset(_dream_have_major)
    unset(_dream_have_minor)
endif()
if(_dream_numbers VERSION_EQUAL PACKAGE_FIND_VERSION)
    set(PACKAGE_VERSION_EXACT TRUE)
endif()
unset(_dream_numbers)
