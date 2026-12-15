# The arcade sample for two players over a network (ADR 0114), with the arcade's scene and screens,
# and its dedicated server, dream_arcade_duo_server (ADR 0117).
dream_add_game(dream_arcade_duo
    SOURCES src/arcade_duo.cpp
    CONFIG dream.toml
    ASSETS assets ../arcade_demo/assets ../assets
    APPLICATION_ID org.dreamengine.arcade_duo
    DISPLAY_NAME "Dream Arcade Duo"
    SERVER
)

if(DREAM_BUILD_TESTS)
    # Both ends in one program under a simulated network, through memory and through ENet on
    # 127.0.0.1: the guest must see the host's crates where they are, and both must score.
    foreach(transport IN ITEMS loopback enet)
        dream_add_game(dream_arcade_duo_${transport}_check SOURCES src/arcade_duo.cpp
            CONFIG tests/${transport}.toml ASSETS assets ../arcade_demo/assets ../assets)
        if(NOT CMAKE_CROSSCOMPILING)
            add_test(NAME dream_arcade_duo_${transport}_check
                COMMAND dream_arcade_duo_${transport}_check)
            set_tests_properties(dream_arcade_duo_${transport}_check PROPERTIES
                PASS_REGULAR_EXPRESSION
                    "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes"
                ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        endif()
    endforeach()

    # A server and two guests in one program, on the server's modules, through ENet on 127.0.0.1
    # under a simulated network (ADR 0117): both guests see the server's crates, and both score.
    dream_add_game(dream_arcade_duo_server_check SOURCES src/arcade_duo.cpp
        CONFIG tests/server.toml ASSETS assets ../arcade_demo/assets ../assets)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_arcade_duo_server_check COMMAND dream_arcade_duo_server_check)
        set_tests_properties(dream_arcade_duo_server_check PROPERTIES
            PASS_REGULAR_EXPRESSION
                "duo: peers=2 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes")
    endif()
endif()
