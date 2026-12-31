# GLOBAL because the game's final link needs SDL's targets, and it happens in another directory.
find_package(SDL3 CONFIG REQUIRED GLOBAL)

# Platform::post_http through the system's own HTTP client: Java's on Android, and the
# system_http library's elsewhere (ADRs 0043, 0108, 0109 and 0119); Platform::open_websocket
# through the library's WebSockets, over Java's sockets on Android (ADR 0133).
dream_add_module(platform sdl3
    SOURCES src/sdl_platform.cpp src/display_modes.cpp src/http_post.cpp src/websocket.cpp
    LIBRARIES SDL3::SDL3 dream::library_system_http)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_platform_sdl3_tests
        SOURCES
            tests/test_main.cpp
            tests/display_modes_test.cpp
            tests/files_test.cpp
        LIBRARIES
            dream::module_platform_sdl3
            SDL3::SDL3
    )
    target_include_directories(dream_platform_sdl3_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
endif()
