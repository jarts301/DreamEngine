# Color vision (ADR 0103): a harvest whose ripe and unripe fruit color-blind players confuse, the
# filters that set them apart, and the view those players have without one.
dream_add_feature_sample(color_vision
    SOURCES src/color_vision.cpp
    ASSETS assets ../assets "${DREAM_SETTINGS_MENU_ASSETS}"
    APPLICATION_ID org.dreamengine.color_vision
    DISPLAY_NAME "Dream Color Vision"
    NULL_PASS "frames=5 draws=[1-9][0-9]* vision=deuteranopia strength=100% simulated=no"
    WARP
)
