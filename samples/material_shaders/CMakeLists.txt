# Material shaders: the game's own looks for models' materials, built on the engine's surface. Leaves
# that sway, crates that dissolve, light around a character and rippling water. See
# docs/guides/material-shaders.md and docs/adr/0143.
dream_add_feature_sample(material_shaders
    SOURCES src/material_shaders.cpp
    ASSETS assets ../assets ../assets_3d ../forest/assets
    MATERIAL_SHADERS
        shaders/dissolve.slang
        shaders/rim.slang
        shaders/ripples.slang
        shaders/sway.slang
    APPLICATION_ID org.dreamengine.material_shaders
    DISPLAY_NAME "Dream Material Shaders"
    NULL_PASS "frames=5 draws=[1-9][0-9]*"
    WARP
)
