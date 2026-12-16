# A platform for dedicated servers (ADR 0117): no window, real files, and a program that runs until
# Ctrl+C, SIGINT or SIGTERM stops it. It sends HTTP requests with the system's own client, through
# the system_http library (ADR 0119), so a server can reach online services.
dream_add_module(platform headless SOURCES src/headless_platform.cpp
    LIBRARIES dream::library_system_http)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_platform_headless_tests
        SOURCES
            tests/test_main.cpp
            tests/headless_platform_test.cpp
        LIBRARIES
            dream::module_platform_headless
    )
endif()
