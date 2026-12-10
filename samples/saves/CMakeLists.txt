dream_add_game(dream_saves
    SOURCES src/saves.cpp
    CONFIG dream.toml
    APPLICATION_ID org.dreamengine.saves
    DISPLAY_NAME "Dream Saves"
)

if(DREAM_BUILD_TESTS)
    # The sample run to its end with `local_files` and the `local` cloud, then with saves in memory
    # and no cloud (ADR 0097). Each run writes an old save first, so every run prints the same.
    foreach(backends IN ITEMS local null)
        dream_add_game(dream_saves_${backends} SOURCES src/saves.cpp CONFIG tests/${backends}.toml)
    endforeach()
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_saves_local COMMAND dream_saves_local)
        set_tests_properties(dream_saves_local PROPERTIES
            PASS_REGULAR_EXPRESSION
                "saves: loaded=5 migrated_from=1 saved=6 recovered=5 backup=yes downloaded=6 failed=0"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        add_test(NAME dream_saves_null COMMAND dream_saves_null)
        set_tests_properties(dream_saves_null PROPERTIES
            PASS_REGULAR_EXPRESSION
                "saves: loaded=5 migrated_from=1 saved=6 recovered=none backup=no downloaded=none failed=0"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()
endif()
