# A lake among wooded hills: thousands of plants that the graphics card chooses from, and water with
# waves that things float on. See docs/guides/nature.md.
dream_add_feature_sample(nature
    SOURCES src/nature.cpp
    ASSETS assets ../assets ../assets_3d ../forest/assets
    MATERIAL_SHADERS
        ../material_shaders/shaders/sway.slang
    APPLICATION_ID org.dreamengine.nature
    DISPLAY_NAME "Dream Nature"
    NULL_PASS "frames=5 draws=[1-9][0-9]* plants=[1-9][0-9]* water=1"
    WARP
    # Where trees, and a part of one that is close, once vanished on Vulkan alone.
    VULKAN_VIEWS
        "trees|camera = [-28.25, 4.6, 2.864]"
        "leaves|camera = [-19.2, 4.4, 20.0]"
)
