# The icon cook tool (ADR 0138), which makes a game's icon for Windows and Android at build time. It
# needs only stb, and builds either inside the engine's build, for PC builds, or on its own, as the
# vcpkg port in cmake/ports/dream-icon-cook does for builds that cross-compile, such as Android's.
cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dream_icon_cook LANGUAGES CXX)
endif()

find_path(DREAM_ICON_STB_INCLUDE_DIR stb_image_resize2.h REQUIRED)

add_executable(dream_icon_cook icon_cook.cpp)
target_compile_features(dream_icon_cook PRIVATE cxx_std_20)
target_include_directories(dream_icon_cook SYSTEM PRIVATE ${DREAM_ICON_STB_INCLUDE_DIR})
# stb's sources are the C kind the engine's warnings don't hold to, so the engine's settings apply
# only inside its build, where they are known to pass; on its own, the same essentials.
if(COMMAND dream_configure_target)
    dream_configure_target(dream_icon_cook)
elseif(MSVC)
    target_compile_options(dream_icon_cook PRIVATE /permissive- /utf-8 /EHs-c- /GR-)
    target_compile_definitions(dream_icon_cook PRIVATE _HAS_EXCEPTIONS=0 NOMINMAX
        _CRT_SECURE_NO_WARNINGS)
    target_sources(dream_icon_cook PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../cmake/utf8.manifest")
else()
    target_compile_options(dream_icon_cook PRIVATE -fno-exceptions -fno-rtti)
endif()

install(TARGETS dream_icon_cook RUNTIME DESTINATION bin)

if(DREAM_BUILD_TESTS AND COMMAND dream_configure_target)
    # Makes the tests' icons, plain squares, in the build folder, and reads back what was made.
    add_executable(dream_icon_check tests/icon_check.cpp)
    target_include_directories(dream_icon_check SYSTEM PRIVATE ${DREAM_ICON_STB_INCLUDE_DIR})
    dream_configure_target(dream_icon_check)
    add_test(NAME dream_icon
        COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/icon_test"
            "-DCOOK=$<TARGET_FILE:dream_icon_cook>" "-DCHECK=$<TARGET_FILE:dream_icon_check>"
            "-DGENERATOR=${CMAKE_GENERATOR}" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
            "-DCOMPILER=${CMAKE_CXX_COMPILER}"
            -P "${DreamEngine_SOURCE_DIR}/cmake/tests/icon_test.cmake")
endif()
