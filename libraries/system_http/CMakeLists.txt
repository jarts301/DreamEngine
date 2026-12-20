# The system's own HTTP clients, for the platform backends' Platform::post_http (ADRs 0043, 0108,
# 0109 and 0119): WinHTTP on Windows, the system's libcurl on Linux, loaded when first needed, and
# NSURLSession on Macs and iPhones. Android's, Java's, needs SDL's Java environment, so the sdl3
# backend keeps it. WebSockets too (ADR 0133): the systems' own where they have them, and elsewhere
# framed by websocket.cpp over a connection libcurl or, on Android, Java opens.
set(sources src/system_http.cpp src/websocket.cpp)
if(APPLE)
    list(APPEND sources src/system_http_apple.mm)
    set_source_files_properties(src/system_http_apple.mm PROPERTIES LANGUAGE CXX
        COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND sources src/system_http_linux.cpp)
endif()
dream_add_library(system_http SOURCES ${sources})
if(WIN32)
    target_link_libraries(dream_library_system_http PRIVATE winhttp)
elseif(APPLE)
    target_link_libraries(dream_library_system_http PRIVATE "-framework Foundation")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(dream_library_system_http PRIVATE ${CMAKE_DL_LIBS})
endif()

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_library_system_http_tests
        SOURCES
            tests/system_http_test.cpp
        LIBRARIES
            dream::library_system_http
    )
endif()
