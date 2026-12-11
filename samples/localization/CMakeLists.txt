dream_add_game(dream_localization
    SOURCES src/localization.cpp
    CONFIG dream.toml
    ASSETS assets
    APPLICATION_ID org.dreamengine.localization
    DISPLAY_NAME "Dream Localization"
)

if(DREAM_BUILD_TESTS)
    # The sample shows its text in each of its languages, then with `null`, which shows keys
    # (ADR 0098). The system's language, which it reports last, depends on the machine.
    dream_add_game(dream_localization_null SOURCES src/localization.cpp CONFIG tests/null.toml)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_localization_po COMMAND dream_localization)
        set_tests_properties(dream_localization_po PROPERTIES
            PASS_REGULAR_EXPRESSION
                "localization: en=\\[Start / 1 coin / 2 coins / 5 coins / 22 coins / Hello, Ana! / Made with DreamEngine\\] es=\\[Empezar / 1 moneda / 2 monedas / 5 monedas / 22 monedas / ¡Hola, Ana! / Made with DreamEngine\\] pl=\\[Zacznij / 1 moneta / 2 monety / 5 monet / 22 monety / Cześć, Ana! / Made with DreamEngine\\] system="
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        add_test(NAME dream_localization_null COMMAND dream_localization_null)
        set_tests_properties(dream_localization_null PROPERTIES
            PASS_REGULAR_EXPRESSION
                "localization: system=none menu.start / coins 2 / greeting / credits"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()
endif()
