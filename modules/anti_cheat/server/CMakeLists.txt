# Cheat detection on a host or dedicated server (ADR 0121): a score for each player from what was
# refused, which warns and kicks.
dream_add_module(anti_cheat server SOURCES src/server_anti_cheat.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_anti_cheat_server_tests
        SOURCES
            tests/test_main.cpp
            tests/server_anti_cheat_test.cpp
        LIBRARIES
            dream::module_anti_cheat_server
    )
endif()
