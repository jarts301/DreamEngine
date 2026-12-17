# The arcade sample for two players over a network (ADR 0114), with the arcade's scene and screens,
# its dedicated server, dream_arcade_duo_server (ADR 0117), and online play (ADR 0119).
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

    # The same, but the second guest cheats (ADR 0121): the server refuses all five rules it
    # breaks, limits its flood and its inputs, and disconnects it with the reason, while the
    # honest guest's crates match and it scores. The server knows each guest's account, and bans
    # the cheater's, which matchmaking then refuses (ADR 0122).
    dream_add_game(dream_arcade_duo_cheat_check SOURCES src/arcade_duo.cpp
        CONFIG tests/cheat.toml ASSETS assets ../arcade_demo/assets ../assets)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_arcade_duo_cheat_check COMMAND dream_arcade_duo_cheat_check)
        set_tests_properties(dream_arcade_duo_cheat_check PROPERTIES
            PASS_REGULAR_EXPRESSION
                "duo: peers=1 states=[1-9][0-9]+ crates_match=yes .* kicked=1 told=yes rules_broken=5 refused_throws=[1-9][0-9]* limited=[1-9][0-9]* dropped_inputs=[1-9][0-9]* honest_score=[1-9] verified=2 .* banned=yes")
    endif()

    # The same, but the guests find the server through the local online services, which it offers
    # itself to, and check it by the key they give (ADR 0119).
    dream_add_game(dream_arcade_duo_online_check SOURCES src/arcade_duo.cpp
        CONFIG tests/online.toml ASSETS assets ../arcade_demo/assets ../assets)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_arcade_duo_online_check COMMAND dream_arcade_duo_online_check)
        set_tests_properties(dream_arcade_duo_online_check PROPERTIES
            PASS_REGULAR_EXPRESSION
                "duo: peers=2 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes refused_messages=0 online_matches=2 .* verified=2 ")
    endif()

    # Friends and a lobby (ADR 0122): two guests choose names, become friends, and meet in a lobby
    # that starts them together on the server, which checks who each is.
    dream_add_game(dream_arcade_duo_lobby_check SOURCES src/arcade_duo.cpp
        CONFIG tests/lobby.toml ASSETS assets ../arcade_demo/assets ../assets)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_arcade_duo_lobby_check COMMAND dream_arcade_duo_lobby_check)
        set_tests_properties(dream_arcade_duo_lobby_check PROPERTIES
            PASS_REGULAR_EXPRESSION
                "duo: peers=2 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* .* encrypted=yes .* online_matches=2 .* verified=2 lobby_matches=2 friends=yes chat=yes")
    endif()

    # Through the relay (ADR 0123), with a relay in the program: a host opens a room and a guest
    # joins it by its code; and a lobby with no free server starts on its owner's room.
    foreach(check IN ITEMS relay relay_lobby)
        dream_add_game(dream_arcade_duo_${check}_check SOURCES src/arcade_duo.cpp
            CONFIG tests/${check}.toml ASSETS assets ../arcade_demo/assets ../assets)
    endforeach()
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_arcade_duo_relay_check COMMAND dream_arcade_duo_relay_check)
        set_tests_properties(dream_arcade_duo_relay_check PROPERTIES
            PASS_REGULAR_EXPRESSION
                "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes refused_messages=0 .* relayed=yes")
        add_test(NAME dream_arcade_duo_relay_lobby_check COMMAND dream_arcade_duo_relay_lobby_check)
        set_tests_properties(dream_arcade_duo_relay_lobby_check PROPERTIES
            PASS_REGULAR_EXPRESSION
                "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* .* encrypted=yes refused_messages=0 .* lobby_matches=2 friends=yes chat=yes .* relayed=yes")
    endif()
endif()
