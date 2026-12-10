# Achievements kept on the device, for games without a store's, and to build and test a game's
# achievements before it has one (ADR 0094).
dream_add_module(achievements local SOURCES src/local_achievements.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_achievements_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_achievements_test.cpp
        LIBRARIES
            dream::module_achievements_local
    )
endif()
