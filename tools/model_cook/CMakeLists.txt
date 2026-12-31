# The model cook tool (ADR 0042, 0072, 0144), which makes models' levels of detail, builds their
# clips, and takes out and puts back the images inside them for cooking, at build time. It compiles the engine's own model reading and animation modules, so it reads
# models and builds clips exactly as the runtime does, and builds either
# inside the engine's build, for PC builds, or on its own, as the vcpkg port in
# cmake/ports/dream-model-cook does for builds that cross-compile, such as Android's.
cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dream_model_cook LANGUAGES C CXX)
endif()

set(DREAM_ENGINE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "The engine's source tree")
cmake_path(ABSOLUTE_PATH DREAM_ENGINE_ROOT NORMALIZE)

find_package(Threads REQUIRED)
find_package(meshoptimizer CONFIG REQUIRED)
find_package(ozz-animation CONFIG REQUIRED)
find_package(mikktspace CONFIG REQUIRED)
find_path(DREAM_COOK_CGLTF_INCLUDE_DIR cgltf.h REQUIRED)
find_path(DREAM_COOK_STB_INCLUDE_DIR stb_image.h REQUIRED)
find_path(DREAM_COOK_TOMLPLUSPLUS_INCLUDE_DIR toml++/toml.hpp REQUIRED)

set(root "${DREAM_ENGINE_ROOT}")
add_executable(dream_model_cook
    model_cook.cpp
    write_png.cpp
    "${root}/runtime/src/model_images.cpp"
    "${root}/runtime/src/model_parse.cpp"
    "${root}/modules/animation/ozz/src/ozz_animation_system.cpp"
    "${root}/modules/animation/null/src/null_animation_system.cpp"
    "${root}/modules/mesh_simplifier/meshoptimizer/src/meshoptimizer_simplifier.cpp"
    "${root}/modules/mesh_simplifier/null/src/null_simplifier.cpp"
    "${root}/modules/tangent_generator/mikktspace/src/mikktspace_tangent_generator.cpp"
    "${root}/modules/tangent_generator/null/src/null_tangent_generator.cpp"
    "${root}/core/src/archive.cpp"
    "${root}/core/src/assert.cpp"
    "${root}/core/src/config.cpp"
    "${root}/core/src/crash_handler_posix.cpp"
    "${root}/core/src/crash_handler_windows.cpp"
    "${root}/core/src/crash_report.cpp"
    "${root}/core/src/job_system.cpp"
    "${root}/core/src/linear_allocator.cpp"
    "${root}/core/src/log.cpp"
    "${root}/core/src/memory.cpp"
    "${root}/core/src/memory_reserve.cpp"
    "${root}/core/src/module_project.cpp"
    "${root}/core/src/module_registry.cpp"
    "${root}/core/src/pool_allocator.cpp"
    "${root}/core/src/process_stats.cpp"
    "${root}/core/src/profile.cpp"
    "${root}/core/src/version.cpp"
)
target_compile_features(dream_model_cook PRIVATE cxx_std_20)
file(GLOB interface_includes LIST_DIRECTORIES true "${root}/interfaces/*/include")
target_include_directories(dream_model_cook PRIVATE
    "${root}/core/include" "${root}/runtime/include" ${interface_includes})
target_include_directories(dream_model_cook SYSTEM PRIVATE
    ${DREAM_COOK_CGLTF_INCLUDE_DIR} ${DREAM_COOK_STB_INCLUDE_DIR}
    ${DREAM_COOK_TOMLPLUSPLUS_INCLUDE_DIR})
target_link_libraries(dream_model_cook PRIVATE
    Threads::Threads meshoptimizer::meshoptimizer mikktspace::mikktspace
    ozz::animation_offline ozz::animation ozz::base)
target_compile_definitions(dream_model_cook PRIVATE
    DREAM_VERSION_MAJOR=0 DREAM_VERSION_MINOR=0 DREAM_VERSION_PATCH=0 "DREAM_VERSION_TEXT=\"0.0.0\"")
if(WIN32)
    target_link_libraries(dream_model_cook PRIVATE psapi dbghelp)
endif()
# The engine's settings: inside its build, its own function; on its own, the same essentials.
if(COMMAND dream_configure_target)
    dream_configure_target(dream_model_cook)
elseif(MSVC)
    target_compile_options(dream_model_cook PRIVATE
        /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /EHs-c- /GR-)
    target_compile_definitions(dream_model_cook PRIVATE _HAS_EXCEPTIONS=0 NOMINMAX
        WIN32_LEAN_AND_MEAN)
    target_sources(dream_model_cook PRIVATE "${DREAM_ENGINE_ROOT}/cmake/utf8.manifest")
else()
    target_compile_options(dream_model_cook PRIVATE -fno-exceptions -fno-rtti)
endif()

install(TARGETS dream_model_cook RUNTIME DESTINATION bin)

# Cooking the images inside a model, with the ktx tool that cooks games' textures (ADR 0144).
if(DREAM_BUILD_TESTS AND DREAM_COOK_TEXTURES)
    file(GLOB ktx_dirs "${VCPKG_INSTALLED_DIR}/*/tools/ktx")
    find_program(DREAM_KTX ktx HINTS ${ktx_dirs} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    if(DREAM_KTX)
        add_test(NAME dream_cook_model_images
            COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/cook_model_images_test"
                "-DMODEL_COOK=$<TARGET_FILE:dream_model_cook>" "-DKTX=${DREAM_KTX}"
                "-DCONFIG=${root}/samples/render_demo/dream.toml"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cook_model_images_test.cmake")
    endif()
endif()
