# Builds that look for mistakes with memory while the tests run, and the fuzzers (ADR 0142). The
# linux-sanitize and windows-sanitize presets turn all of it on; windows-full-sanitize checks the rest
# of the engine, the samples and the editor too, with no fuzzers.

option(DREAM_SANITIZE "Check memory use, and on Clang undefined behavior, while programs run" OFF)
option(DREAM_BUILD_FUZZERS "Build fuzz/, which feeds broken files and messages to the engine" OFF)
# Modules are otherwise built only for a game or sample that lists them (ADR 0006).
option(DREAM_BUILD_ALL_MODULES
    "Build and test the modules that need no window, graphics or sound library, with no game" OFF)

# These are set for every target from here on, engine or not, since the checks reach only the code
# compiled with them.
if(DREAM_SANITIZE)
    if(MSVC)
        # The debugger's own checks don't go with these.
        string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
        # vcpkg's libraries aren't built with these checks, and the two would otherwise not link. The
        # last is newer compilers', which mark std::optional too.
        add_compile_definitions(_DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION
            _DISABLE_OPTIONAL_ANNOTATION)
    else()
        # vptr needs RTTI, which the engine is built without (ADR 0002). The first problem ends the
        # program, so a test can't pass with one.
        set(_dream_sanitizers -fsanitize=address,undefined -fno-sanitize=vptr
            -fno-sanitize-recover=all)
        add_compile_options(${_dream_sanitizers} -fno-omit-frame-pointer)
        add_link_options(${_dream_sanitizers})
        # The standard library checks indexes and iterators itself.
        add_compile_definitions(_GLIBCXX_ASSERTIONS)
    endif()
endif()

# A fuzzer learns which inputs reach new code from code compiled to report where it goes.
if(DREAM_BUILD_FUZZERS)
    if(NOT DREAM_SANITIZE)
        message(FATAL_ERROR "DREAM_BUILD_FUZZERS needs DREAM_SANITIZE: without it, most of what a "
                            "fuzzer finds goes unseen.")
    endif()
    if(MSVC)
        add_compile_options(/fsanitize-coverage=edge /fsanitize-coverage=inline-8bit-counters
            /fsanitize-coverage=trace-cmp /fsanitize-coverage=trace-div)
        # What that code calls, which only the fuzzers' own option brings by itself.
        add_link_options($<IF:$<CONFIG:Debug>,sancovd.lib,sancov.lib>)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(-fsanitize=fuzzer-no-link)
        add_link_options(-fsanitize=fuzzer-no-link)
    else()
        message(FATAL_ERROR "DREAM_BUILD_FUZZERS needs Clang or MSVC: GCC has no libFuzzer.")
    endif()
endif()

# A test that passes by a line in its log passes whatever its program does after that line, and
# whatever it returns. This makes a sanitizer's report fail every test of `folder` and those in it.
function(dream_fail_tests_on_reports folder)
    if(CMAKE_VERSION VERSION_LESS 3.28)
        message(FATAL_ERROR "The sanitizer presets need CMake 3.28 or later.")
    endif()
    get_property(tests DIRECTORY "${folder}" PROPERTY TESTS)
    foreach(test IN LISTS tests)
        set_property(TEST "${test}" DIRECTORY "${folder}" APPEND PROPERTY
            FAIL_REGULAR_EXPRESSION "ERROR: AddressSanitizer|runtime error: ")
    endforeach()
    get_property(folders DIRECTORY "${folder}" PROPERTY SUBDIRECTORIES)
    foreach(inner IN LISTS folders)
        dream_fail_tests_on_reports("${inner}")
    endforeach()
endfunction()

# What DREAM_BUILD_ALL_MODULES leaves out: modules that need a system's graphics, windows or sound,
# whose libraries tools/sanitize/vcpkg.json doesn't list. A new module is built unless it is here.
set(DREAM_MODULES_LEFT_OUT
    audio/portaudio input_device/sdl3_gamepad platform/sdl3 rhi/directx rhi/directx12 rhi/metal
    rhi/opengl rhi/opengles rhi/vulkan vibration/core_haptics vibration/sdl3_haptic)

function(dream_add_all_modules)
    file(GLOB files RELATIVE "${DreamEngine_SOURCE_DIR}/modules" CONFIGURE_DEPENDS
        "${DreamEngine_SOURCE_DIR}/modules/*/*/CMakeLists.txt")
    foreach(file IN LISTS files)
        cmake_path(GET file PARENT_PATH module)
        string(REPLACE "/" "_" name "${module}")
        if(NOT module IN_LIST DREAM_MODULES_LEFT_OUT AND NOT TARGET dream_module_${name})
            add_subdirectory("${DreamEngine_SOURCE_DIR}/modules/${module}"
                "${DreamEngine_BINARY_DIR}/modules/${module}")
        endif()
    endforeach()
endfunction()
