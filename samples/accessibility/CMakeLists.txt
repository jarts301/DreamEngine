# Accessibility options (ADR 0102): text the player sizes, and subtitles, with their rows in the
# engine's settings menu.
dream_add_feature_sample(accessibility
    SOURCES src/accessibility.cpp
    ASSETS assets "${DREAM_SETTINGS_MENU_ASSETS}"
    APPLICATION_ID org.dreamengine.accessibility
    DISPLAY_NAME "Dream Accessibility"
    NULL_PASS "frames=5 language=en text=150% subtitles=on lines=3"
    WARP
)
