# Presence logged and kept on the device, to see what a game would show its players' friends
# before it has a store's (ADR 0096).
dream_add_module(presence local SOURCES src/local_presence.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_presence_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_presence_test.cpp
        LIBRARIES
            dream::module_presence_local
    )
endif()
