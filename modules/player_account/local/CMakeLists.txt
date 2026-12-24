# A made-up account, to try linking a player and finding them again before the game has a store's
# (ADR 0152).
dream_add_module(player_account local SOURCES src/local_player_account.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_player_account_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_player_account_test.cpp
        LIBRARIES
            dream::module_player_account_local
    )
endif()
