# GLOBAL because the game's final link needs SDL's targets, and it happens in another directory.
find_package(SDL3 CONFIG REQUIRED GLOBAL)

set(sources src/sdl_platform.cpp src/http_post.cpp)
if(APPLE)
    # Platform::post_http through NSURLSession (ADR 0108).
    list(APPEND sources src/http_post_apple.mm)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Platform::post_http through the system's libcurl, loaded when needed (ADR 0109).
    list(APPEND sources src/http_post_linux.cpp)
endif()
dream_add_module(platform sdl3 SOURCES ${sources} LIBRARIES SDL3::SDL3 APPLE_FRAMEWORKS Foundation)
if(WIN32)
    # Platform::post_http's HTTPS client, which comes with Windows (ADR 0043).
    target_link_libraries(dream_module_platform_sdl3 PRIVATE winhttp)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(dream_module_platform_sdl3 PRIVATE ${CMAKE_DL_LIBS})
endif()
