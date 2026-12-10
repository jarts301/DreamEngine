# Leaderboards kept on the device, for games without a store's, and to build and test a game's
# leaderboards before it has one (ADR 0095).
dream_add_module(leaderboards local SOURCES src/local_leaderboards.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_leaderboards_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_leaderboards_test.cpp
        LIBRARIES
            dream::module_leaderboards_local
    )
endif()
