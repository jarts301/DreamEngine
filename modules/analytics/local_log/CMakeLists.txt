# Analytics events written to the game's log, to see what a game sends before it sends it
# (ADR 0108).
dream_add_module(analytics local_log SOURCES src/local_log_analytics.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_analytics_local_log_tests
        SOURCES
            tests/test_main.cpp
            tests/local_log_analytics_test.cpp
        LIBRARIES
            dream::module_analytics_local_log
    )
endif()
