dream_add_game(dream_privacy
    SOURCES src/privacy.cpp
    CONFIG dream.toml
    APPLICATION_ID org.dreamengine.privacy
    DISPLAY_NAME "Dream Privacy"
)

if(DREAM_BUILD_TESTS)
    # The sample run to its end by a player who agrees, by one who refuses, and with `null`
    # backends (ADR 0108). Answers stay in the user folder, so later runs ask nothing and print the
    # same.
    foreach(check IN ITEMS refused null)
        dream_add_game(dream_privacy_${check} SOURCES src/privacy.cpp CONFIG tests/${check}.toml)
    endforeach()
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_privacy COMMAND dream_privacy)
        set_tests_properties(dream_privacy PROPERTIES
            PASS_REGULAR_EXPRESSION "privacy: analytics=allowed events=2 ad=personalized"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        add_test(NAME dream_privacy_refused COMMAND dream_privacy_refused)
        set_tests_properties(dream_privacy_refused PROPERTIES
            PASS_REGULAR_EXPRESSION "privacy: analytics=refused events=0 ad=not personalized"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        add_test(NAME dream_privacy_null COMMAND dream_privacy_null)
        set_tests_properties(dream_privacy_null PROPERTIES
            PASS_REGULAR_EXPRESSION "privacy: analytics=refused events=0 ad=none"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()
endif()
