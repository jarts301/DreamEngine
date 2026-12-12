# Quality (ADR 0105): the presets a player chooses between, the engine's own choice from how fast
# it measures the GPU to be, and a limit on frames a second.
dream_add_feature_sample(quality
    SOURCES src/quality.cpp
    ASSETS assets ../assets ../assets_3d "${DREAM_SETTINGS_MENU_ASSETS}"
    APPLICATION_ID org.dreamengine.quality
    DISPLAY_NAME "Dream Quality"
    NULL_PASS "frames=5 draws=[1-9][0-9]* quality=low chosen=low measured=no"
    WARP
)
