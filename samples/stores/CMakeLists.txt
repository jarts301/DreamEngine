dream_add_game(dream_stores
    SOURCES src/stores.cpp
    CONFIG dream.toml
    APPLICATION_ID org.dreamengine.stores
    DISPLAY_NAME "Dream Stores"
)

if(DREAM_BUILD_TESTS)
    # The sample run to its end with the `local` backends, then with `null` ones (ADR 0094, 0095, 0096). The
    # local run's purchases stay in its user folder, so a second run restores the permanent product
    # instead of buying it, and prints the same.
    foreach(backends IN ITEMS local null)
        dream_add_game(dream_stores_${backends} SOURCES src/stores.cpp CONFIG tests/${backends}.toml)
    endforeach()
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_stores_local COMMAND dream_stores_local)
        set_tests_properties(dream_stores_local PROPERTIES
            PASS_REGULAR_EXPRESSION
                "stores: achievements=2 unlocked=first_purchase products=2 coins=100 consumed=1 no_ads=owned scores=4 rank=3 cloud=saved presence=shown ad=closed reward=50 failed=0"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        add_test(NAME dream_stores_null COMMAND dream_stores_null)
        set_tests_properties(dream_stores_null PROPERTIES
            PASS_REGULAR_EXPRESSION
                "stores: achievements=0 unlocked=none products=0 coins=0 consumed=0 no_ads=not owned scores=0 rank=none cloud=none presence=none ad=none reward=0 failed=0"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()
endif()
