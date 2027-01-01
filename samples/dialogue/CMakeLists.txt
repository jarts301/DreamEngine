# A conversation written in Ink, with choices, in two languages, that changes the scene. See
# docs/guides/dialogue.md.
dream_add_feature_sample(dialogue
    SOURCES src/dialogue.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.dialogue
    DISPLAY_NAME "Dream Dialogue"
    NULL_PASS "frames=5 speaker=.PH. Keeper choices=2 lit=1 met=1"
    WARP
)
