# Metal ships with macOS and iOS, so there is nothing for vcpkg to install.
if(NOT APPLE)
    message(FATAL_ERROR "The 'metal' graphics backend can only be built for macOS and iOS. Remove "
                        "it from the [modules.${DREAM_PLATFORM}] table, or list it only under "
                        "[modules.macos] and [modules.ios].")
endif()

# Shaders are the Metal Shading Language, which slangc writes and DreamMetalShader.cmake checks and
# renumbers; the device compiles them when loading them (ADR 0090). The suffix matches
# Device::shader_file_suffix in metal_device.cpp; the profile isn't passed to slangc.
dream_add_module(rhi metal
    SOURCES src/metal_device.cpp
    LIBRARIES "-framework Metal" "-framework QuartzCore" "-framework Foundation"
    SHADER_SUFFIX .msl
    SHADER_TARGET metal
    SHADER_PROFILE msl
)

# Objective-C++, for the Metal API, with automatic reference counting: Metal objects held in the
# device's C++ structures are released with them.
set_source_files_properties(src/metal_device.cpp PROPERTIES
    COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc")

if(DREAM_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    # Every Mac with Apple silicon has a Metal GPU, and drawing goes to a layer that no window
    # shows, so the tests need no display.
    dream_add_test(dream_rhi_metal_tests
        SOURCES
            tests/test_main.cpp
            tests/metal_device_test.cpp
        LIBRARIES
            dream::module_rhi_metal
            "-framework Metal"
            "-framework QuartzCore"
            "-framework Foundation"
    )
    set_source_files_properties(tests/metal_device_test.cpp PROPERTIES
        COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc")
endif()
