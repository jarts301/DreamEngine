# GLOBAL because the game's final link needs these targets, and it happens in another directory.
find_package(VulkanHeaders CONFIG REQUIRED GLOBAL)
find_package(volk CONFIG REQUIRED GLOBAL)
find_package(VulkanMemoryAllocator CONFIG REQUIRED GLOBAL)

dream_add_module(rhi vulkan
    SOURCES src/vulkan_device.cpp
    LIBRARIES Vulkan::Headers volk::volk_headers GPUOpen::VulkanMemoryAllocator ${CMAKE_DL_LIBS}
    SHADER_SUFFIX .spv
    SHADER_TARGET spirv
    SHADER_PROFILE spirv_1_3
    NEWER_SHADER_SUFFIX .spv
    NEWER_SHADER_TARGET spirv
    NEWER_SHADER_PROFILE spirv_1_4
)

# Vulkan's structs have many optional fields, and leaving them zeroed is the normal way to use them.
if(NOT MSVC)
    target_compile_options(dream_module_rhi_vulkan PRIVATE -Wno-missing-field-initializers)
endif()

target_compile_definitions(dream_module_rhi_vulkan PRIVATE
    $<$<PLATFORM_ID:Windows>:VK_USE_PLATFORM_WIN32_KHR>
    $<$<PLATFORM_ID:Android>:VK_USE_PLATFORM_ANDROID_KHR>
    $<$<PLATFORM_ID:Darwin,iOS>:VK_USE_PLATFORM_METAL_EXT>
)

# iOS has no Vulkan loader: games link MoltenVK itself, from the Vulkan SDK's xcframework, which
# the SDK's installer puts in /usr/local/lib, or VULKAN_SDK names (ADR 0088).
if(IOS)
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(moltenvk_slice ios-arm64_x86_64-simulator)
    else()
        set(moltenvk_slice ios-arm64)
    endif()
    set(moltenvk_hints /usr/local/lib)
    if(DEFINED ENV{VULKAN_SDK})
        list(PREPEND moltenvk_hints "$ENV{VULKAN_SDK}/lib" "$ENV{VULKAN_SDK}/../iOS/lib")
    endif()
    find_file(DREAM_MOLTENVK_IOS "MoltenVK.xcframework/${moltenvk_slice}/libMoltenVK.a"
        PATHS ${moltenvk_hints} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    if(NOT DREAM_MOLTENVK_IOS)
        message(FATAL_ERROR "The vulkan module on iOS links MoltenVK from the Vulkan SDK, whose "
            "MoltenVK.xcframework wasn't found in ${moltenvk_hints}. Install the SDK from "
            "https://vulkan.lunarg.com/sdk/home#mac, with its iOS part, or set VULKAN_SDK.")
    endif()
    target_link_libraries(dream_module_rhi_vulkan PRIVATE "${DREAM_MOLTENVK_IOS}"
        "-framework Metal" "-framework IOSurface" "-framework QuartzCore" "-framework UIKit"
        "-framework Foundation" "-framework CoreGraphics")
endif()
