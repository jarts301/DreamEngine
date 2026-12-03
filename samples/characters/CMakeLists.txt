# Characters: people walking laps of an oval, carried on by their clips' root motion, and one
# standing idle, with a puff of dust and a step at each footstep from the walker's animation events.
# See docs/guides/animation.md.
dream_add_feature_sample(characters
    SOURCES src/characters.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.characters
    DISPLAY_NAME "Dream Characters"
    NULL_PASS "frames=5 draws=[1-9][0-9]* calls=[0-9]+ walkers=3 feet=planted .*steps=[1-9][0-9]* footing=sure"
    WARP
)
