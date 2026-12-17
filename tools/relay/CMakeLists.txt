# The relay (ADR 0123): dream_relay, to run on a computer, and dream_relay_server, the same on the
# headless platform, for a container built with tools/server/Dockerfile. It has no assets.
dream_add_game(dream_relay
    SOURCES src/relay_main.cpp
    CONFIG dream.toml
    DISPLAY_NAME "Dream relay"
    SERVER
)
