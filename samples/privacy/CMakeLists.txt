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
    # With services to send to, packaged for Apple's systems (ADR 0109). On a Mac, the check reads
    # its privacy manifest, and where it keeps crash reports when started as Finder starts it.
    if(APPLE)
        dream_add_game(dream_privacy_services SOURCES src/privacy.cpp CONFIG tests/services.toml
            APPLICATION_ID org.dreamengine.privacy.services DISPLAY_NAME "Dream Privacy Services")
    endif()
    if(APPLE AND NOT IOS)
        add_test(NAME dream_privacy_services_package_build
            COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --config $<CONFIG>
                --target dream_privacy_services_package)
        set_tests_properties(dream_privacy_services_package_build PROPERTIES
            FIXTURES_SETUP dream_privacy_services_package)
        add_test(NAME dream_privacy_services_package
            COMMAND ${CMAKE_COMMAND}
                "-DAPP=${CMAKE_CURRENT_BINARY_DIR}/dream_privacy_services_package/Dream Privacy Services.app"
                -DNAME=dream_privacy_services -DORGANIZATION=DreamEngine
                -DAPPLICATION=DreamPrivacyServices
                "-DDECLARED=NSPrivacyCollectedDataTypeCrashData|NSPrivacyCollectedDataTypeProductInteraction|NSPrivacyAccessedAPICategoryFileTimestamp|NSPrivacyAccessedAPICategorySystemBootTime|NSPrivacyAccessedAPICategoryUserDefaults"
                -P "${DreamEngine_SOURCE_DIR}/cmake/tests/check_privacy_package.cmake")
        set_tests_properties(dream_privacy_services_package PROPERTIES
            FIXTURES_REQUIRED dream_privacy_services_package
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()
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
