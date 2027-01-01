# Builds inkcpp for the engine, in place of its own CMakeLists.txt, which has no rules to install the
# library and builds files for Unreal too.
cmake_minimum_required(VERSION 3.25)
project(inkcpp LANGUAGES CXX)

option(INKCPP_TOOLS "Build the command-line tool, which makes story files" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

file(GLOB sources CONFIGURE_DEPENDS inkcpp/*.cpp inkcpp/collections/*.cpp)
add_library(inkcpp STATIC ${sources})
target_include_directories(inkcpp
    PRIVATE shared/private
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/inkcpp/include>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/shared/public>"
        "$<INSTALL_INTERFACE:include/inkcpp>")

# Its headers have names such as config.h, so they go in a folder of their own.
install(DIRECTORY inkcpp/include/ shared/public/ DESTINATION include/inkcpp
    FILES_MATCHING PATTERN "*.h")
install(TARGETS inkcpp EXPORT inkcpp ARCHIVE DESTINATION lib)
install(EXPORT inkcpp NAMESPACE inkcpp:: FILE inkcpp-config.cmake DESTINATION share/inkcpp)

if(INKCPP_TOOLS)
    file(GLOB compiler_sources CONFIGURE_DEPENDS inkcpp_compiler/*.cpp)
    add_executable(inkcpp_cl inkcpp_cl/inkcpp_cl.cpp inkcpp_cl/test.cpp ${compiler_sources})
    target_compile_definitions(inkcpp_cl PRIVATE INK_EXPOSE_JSON)
    target_include_directories(inkcpp_cl PRIVATE inkcpp_compiler/include shared/private)
    target_link_libraries(inkcpp_cl PRIVATE inkcpp)
    install(TARGETS inkcpp_cl RUNTIME DESTINATION bin)
endif()
