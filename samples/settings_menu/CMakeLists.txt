# The engine's settings menu (ADR 0101), opened from a title screen: display mode, resolution and
# vsync, volumes and language, kept between runs.
dream_add_feature_sample(settings_menu
    SOURCES src/settings_menu.cpp
    ASSETS assets "${DREAM_SETTINGS_MENU_ASSETS}"
    APPLICATION_ID org.dreamengine.settings_menu
    DISPLAY_NAME "Dream Settings"
    NULL_PASS "frames=5 open=yes language=en music=60% display_rows=no"
    WARP
)
