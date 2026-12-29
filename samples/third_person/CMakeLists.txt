# A character with a camera behind it: walking, running, jumping, crouching, stairs, a ramp, a lift
# and crates to push, over the shoulder or turning around it. See docs/guides/characters.md.
dream_add_feature_sample(third_person
    SOURCES src/third_person.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.thirdperson
    DISPLAY_NAME "Dream Third Person"
    NULL_PASS "frames=5 height=2\\.00 stands=1 view=over_shoulder"
    WARP
)
