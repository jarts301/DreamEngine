# Fog: mist lying in a valley of trees, a haze over what is far, a glow toward a low sun, and none.
# See docs/guides/fog.md and docs/adr/0146.
dream_add_feature_sample(fog
    SOURCES src/fog.cpp
    ASSETS assets ../assets ../assets_3d ../forest/assets
    MATERIAL_SHADERS ../material_shaders/shaders/ripples.slang
    APPLICATION_ID org.dreamengine.fog
    DISPLAY_NAME "Dream Fog"
    NULL_PASS "frames=5 draws=[1-9][0-9]* fog=mist"
    WARP
)
