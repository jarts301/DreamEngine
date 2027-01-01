# A scene that plays by itself: shots, people who walk, lines, a light and a sound on a timeline. See
# docs/guides/cinematics.md.
dream_add_feature_sample(cinematics
    SOURCES src/cinematics.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.cinematics
    DISPLAY_NAME "Dream Cinematics"
    NULL_PASS "frames=5 playing=1 time=7.8 speaker=Keeper lamp=1"
    WARP
)
