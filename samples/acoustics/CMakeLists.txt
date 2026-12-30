# A radio behind a door, a clock in a hall that echoes, and music that follows the game. See
# docs/guides/sound.md.
dream_add_feature_sample(acoustics
    SOURCES src/acoustics.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.acoustics
    DISPLAY_NAME "Dream Acoustics"
    NULL_PASS "frames=5 "
    WARP
)
