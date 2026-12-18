# A duel for two players kept in step by rollback (ADR 0120).
dream_add_game(dream_rollback_duel
    SOURCES src/rollback_duel.cpp
    CONFIG dream.toml
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.rollback_duel
    DISPLAY_NAME "Dream Rollback Duel"
)

if(DREAM_BUILD_TESTS)
    # Both players in one program under a simulated network, through memory and through ENet on
    # 127.0.0.1, each pressing its own made-up buttons: their fights must stay alike, frame by frame,
    # while guesses go wrong and are played again.
    foreach(transport IN ITEMS loopback enet)
        dream_add_game(dream_rollback_duel_${transport}_check SOURCES src/rollback_duel.cpp
            CONFIG tests/${transport}.toml ASSETS assets ../assets)
        if(NOT CMAKE_CROSSCOMPILING)
            add_test(NAME dream_rollback_duel_${transport}_check
                COMMAND dream_rollback_duel_${transport}_check)
            set_tests_properties(dream_rollback_duel_${transport}_check PROPERTIES
                PASS_REGULAR_EXPRESSION
                    "duel: frames=[1-9][0-9][0-9]+ rollbacks=[1-9][0-9]* replayed=[1-9][0-9]* .* checksums=[1-9][0-9]* desyncs=0 same_state=yes .* hits=[1-9][0-9]* .* encrypted=yes cheat_reports=0"
                ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
        endif()
    endforeach()

    # The second player's network goes for three seconds in the middle of the fight (ADR 0128): it
    # connects again, and the fights go on alike.
    dream_add_game(dream_rollback_duel_reconnect_check SOURCES src/rollback_duel.cpp
        CONFIG tests/reconnect.toml ASSETS assets ../assets)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_rollback_duel_reconnect_check
            COMMAND dream_rollback_duel_reconnect_check)
        set_tests_properties(dream_rollback_duel_reconnect_check PROPERTIES
            PASS_REGULAR_EXPRESSION
                "duel: frames=[1-9][0-9][0-9]+ .* checksums=[1-9][0-9]* desyncs=0 same_state=yes .* hits=[1-9][0-9]* .* encrypted=yes cheat_reports=0 returns=[1-9][0-9]* waited=yes"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()

    # One player's fight drifts, as one that isn't deterministic would: the checksums must say so.
    dream_add_game(dream_rollback_duel_desync_check SOURCES src/rollback_duel.cpp
        CONFIG tests/desync.toml ASSETS assets ../assets)
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME dream_rollback_duel_desync_check COMMAND dream_rollback_duel_desync_check)
        set_tests_properties(dream_rollback_duel_desync_check PROPERTIES
            PASS_REGULAR_EXPRESSION "desyncs=[1-9][0-9]* same_state=no .* cheat_reports=[1-9]"
            ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
    endif()
endif()
