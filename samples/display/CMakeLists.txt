# Display modes and vsync (ADR 0099). It takes the screen for a few seconds, so only the version
# without graphics, in a hidden window, runs with the tests; the others are run by hand.
dream_add_game(dream_display
    SOURCES src/display.cpp
    CONFIG dream.toml
    APPLICATION_ID org.dreamengine.display
    DISPLAY_NAME "Dream Display"
)

if(DREAM_BUILD_TESTS)
    dream_add_game(dream_display_null SOURCES src/display.cpp CONFIG tests/null.toml)
    if(WIN32)
        foreach(backend IN ITEMS directx12 directx opengl)
            dream_add_game(dream_display_${backend}
                SOURCES src/display.cpp CONFIG tests/${backend}.toml)
        endforeach()
    endif()
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_display_null COMMAND dream_display_null)
        set_tests_properties(dream_display_null PROPERTIES
            PASS_REGULAR_EXPRESSION
                "display: modes=no resolutions=0 vsync_on_fps=[0-9]+ vsync_off_fps=[0-9]+ vsync_off_works=no"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()
endif()
