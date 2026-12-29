# Fighting: a character whose clips an animation graph blends, with a sword held by its hand that
# hits the parts of others it passes through. See docs/guides/fighting.md.
dream_add_feature_sample(combat
    SOURCES src/combat.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.combat
    DISPLAY_NAME "Dream Combat"
    NULL_PASS "frames=5 swings=2 hits=1 part=[a-z]+ wall=0 arms=swing"
    WARP
)
