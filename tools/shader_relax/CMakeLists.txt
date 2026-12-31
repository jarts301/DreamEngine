# The shader relax tool (ADR 0078), which rewrites compiled SPIR-V shaders' 16-bit floats as 32-bit
# ones marked RelaxedPrecision at build time. It needs only the C++ standard library, and builds
# either inside the engine's build, for PC builds, or on its own, as the vcpkg port in
# cmake/ports/dream-shader-relax does for builds that cross-compile, such as Android's.
cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dream_shader_relax LANGUAGES CXX)
endif()

add_executable(dream_shader_relax shader_relax.cpp spirv_relax.cpp)
target_compile_features(dream_shader_relax PRIVATE cxx_std_20)
if(COMMAND dream_configure_target)
    dream_configure_target(dream_shader_relax)
elseif(MSVC)
    target_compile_options(dream_shader_relax PRIVATE /permissive- /utf-8 /EHs-c- /GR-)
    target_compile_definitions(dream_shader_relax PRIVATE _HAS_EXCEPTIONS=0 NOMINMAX
        _CRT_SECURE_NO_WARNINGS)
    target_sources(dream_shader_relax PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../cmake/utf8.manifest")
else()
    target_compile_options(dream_shader_relax PRIVATE -fno-exceptions -fno-rtti)
endif()

install(TARGETS dream_shader_relax RUNTIME DESTINATION bin)

if(COMMAND dream_add_test AND DREAM_BUILD_TESTS)
    dream_add_test(dream_shader_relax_tests
        SOURCES tests/spirv_relax_test.cpp spirv_relax.cpp)
    target_include_directories(dream_shader_relax_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
