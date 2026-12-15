# A platform for dedicated servers (ADR 0117): no window, real files, and a program that runs until
# Ctrl+C, SIGINT or SIGTERM stops it.
dream_add_module(platform headless SOURCES src/headless_platform.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_platform_headless_tests
        SOURCES
            tests/test_main.cpp
            tests/headless_platform_test.cpp
        LIBRARIES
            dream::module_platform_headless
    )
endif()
