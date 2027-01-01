# A yard whose shadows are found by rays, where the graphics card traces them, sharp where they start
# and softer farther on. See docs/guides/pc-graphics.md.
dream_add_feature_sample(ray_tracing
    SOURCES src/ray_tracing.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.raytracing
    DISPLAY_NAME "Dream Ray Tracing"
    NULL_PASS "frames=5 draws=[1-9][0-9]* traced=off"
    WARP
    # The others look up shadow maps, as all do where the graphics card doesn't trace rays.
    VULKAN_VIEWS
        "rays|traced = true"
)
