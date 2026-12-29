# Two guards who walk their rounds, notice the hero by sight and by sound, hunt them around walls,
# and lose them again. See docs/guides/enemies.md.
dream_add_feature_sample(enemies
    SOURCES src/enemies.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.enemies
    DISPLAY_NAME "Dream Enemies"
    NULL_PASS "frames=5 "
    WARP
)
