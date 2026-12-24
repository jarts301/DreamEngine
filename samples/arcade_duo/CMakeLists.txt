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
    # Each check is a program run to its end; it passes when its log has `pass`, a regular
    # expression. Tests run it here; on a phone, tools/iphone_checks.py does, reading the
    # expressions from device_checks.tsv in this folder of the build.
    set(_duo_device_checks "")
    function(_duo_check check pass)
        dream_add_game(dream_arcade_duo_${check}_check SOURCES src/arcade_duo.cpp
            CONFIG tests/${check}.toml ASSETS assets ../arcade_demo/assets ../assets)
        if(NOT CMAKE_CROSSCOMPILING)
            add_test(NAME dream_arcade_duo_${check}_check COMMAND dream_arcade_duo_${check}_check)
            set_tests_properties(dream_arcade_duo_${check}_check PROPERTIES
                PASS_REGULAR_EXPRESSION "${pass}" ${ARGN})
        endif()
        set(_duo_device_checks
            "${_duo_device_checks}dream_arcade_duo_${check}_check\t${pass}\n" PARENT_SCOPE)
    endfunction()

    # Both ends in one program under a simulated network, through memory and through ENet on
    # 127.0.0.1: the guest must see the host's crates where they are, and both must score.
    foreach(transport IN ITEMS loopback enet)
        _duo_check(${transport}
            "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endforeach()

    # A server and two guests in one program, on the server's modules, through ENet on 127.0.0.1
    # under a simulated network (ADR 0117): both guests see the server's crates, and both score.
    _duo_check(server
        "duo: peers=2 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes")

    # The same, but each seat has a secret mark that only its own player may see (ADR 0135): each
    # guest is sent its own and never the other's, which the host left out of its states.
    _duo_check(secrets
        "duo: peers=2 states=[1-9][0-9]+ crates_match=yes .* secrets_mine=yes secrets_theirs=0 hidden=[1-9][0-9]*")

    # The same, but the second guest cheats (ADR 0121): the server refuses all five rules it
    # breaks, limits its flood and its inputs, and disconnects it with the reason, while the
    # honest guest's crates match and it scores. The server knows each guest's account, and bans
    # the cheater's, which matchmaking then refuses (ADR 0122).
    _duo_check(cheat
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes .* kicked=1 told=yes rules_broken=5 refused_throws=[1-9][0-9]* limited=[1-9][0-9]* dropped_inputs=[1-9][0-9]* honest_score=[1-9] verified=2 .* banned=yes")

    # The same, but the guests find the server through the local online services, which it offers
    # itself to, and check it by the key they give (ADR 0119).
    _duo_check(online
        "duo: peers=2 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes refused_messages=0 online_matches=2 .* verified=2 ")

    # Ranked play (ADR 0132): two ranked matches on a server the online services rank, each rated,
    # with a rematch between them, and the first guest's history and the leaderboard after.
    _duo_check(ranked
        "duo: peers=2 states=[1-9][0-9]+ crates_match=yes .* encrypted=yes refused_messages=0 online_matches=2 .* verified=2 .* ranked_results=4 rematches=1 history=2 leaderboard=2 around_me=yes .* coins=[1-9][0-9]* data_kept=yes")

    # Getting a player back (ADR 0152): by a linked store account, with what they saved, and by a
    # recovery code, on other devices, until they are deleted.
    _duo_check(accounts "duo: .* accounts=11")

    # Friends and a lobby (ADR 0122): two guests choose names, become friends, and meet in a lobby
    # that starts them together on the server, which checks who each is.
    _duo_check(lobby
        "duo: peers=2 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* .* encrypted=yes .* online_matches=2 .* verified=2 lobby_matches=2 friends=yes chat=yes")

    # Through the relay (ADR 0123), with a relay in the program: a host opens a room and a guest
    # joins it by its code; and a lobby with no free server starts on its owner's room.
    _duo_check(relay
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes refused_messages=0 .* relayed=yes .* direct=no ")
    # The same, but the players then connect directly (ADR 0134), and play on after the guest left
    # the relay's room.
    _duo_check(relay_direct
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* balls=[1-9][0-9]* adopted=[1-9].* encrypted=yes refused_messages=0 .* relayed=yes .* direct=yes ")
    # Relays in regions (ADR 0130): the services list two, and hand out the one in duo.relay_region,
    # the program's own, whose codes start with R; the guest gets the same one by the room's code.
    _duo_check(relay_regions
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes .* encrypted=yes refused_messages=0 .* relayed=yes .* relay_room=R[A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9] ")
    _duo_check(relay_lobby
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* .* encrypted=yes refused_messages=0 .* lobby_matches=2 friends=yes chat=yes .* relayed=yes")

    # A drop in the middle of a match (ADR 0128): the guest's network, or the host's, goes for three
    # seconds, the guest's end connects again and is taken back, and the match goes on to match.
    _duo_check(reconnect
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* .* encrypted=yes refused_messages=0 .* returns=[1-9][0-9]* waited=yes states_after_return=[1-9][0-9]+"
        ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    _duo_check(reconnect_host
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* .* encrypted=yes refused_messages=0 .* returns=[1-9][0-9]* waited=yes states_after_return=[1-9][0-9]+"
        ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    _duo_check(relay_reconnect
        "duo: peers=1 states=[1-9][0-9]+ crates_match=yes scores=[1-9][0-9]*:[1-9][0-9]* .* encrypted=yes refused_messages=0 .* relayed=yes returns=[1-9][0-9]* waited=yes states_after_return=[1-9][0-9]+")

    # Another version (ADR 0129): the host turns away a guest of an older one, saying why, and the
    # online services tell it to update.
    _duo_check(versions
        "duo: peers=0 .* crates_match=no .* update_required=1.0 version_problem=The host plays version 1.0 and this game is version 0.9: update this game"
        ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")

    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/device_checks.tsv"
        CONTENT "${_duo_device_checks}")
endif()
