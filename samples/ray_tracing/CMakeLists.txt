# A yard and a room whose shadows, reflections and light between surfaces are found by rays, where the
# graphics card traces them. See docs/guides/pc-graphics.md.
#
# The first view looks up shadow maps, as all do where the graphics card doesn't trace rays. The
# others are left out on Apple platforms, where MoltenVK traces none, so they could never match.
set(traced_views)
if(NOT APPLE)
    set(traced_views VULKAN_VIEWS "rays|traced = true" "room|traced = true\nroom = true")
endif()

dream_add_feature_sample(ray_tracing
    SOURCES src/ray_tracing.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.raytracing
    DISPLAY_NAME "Dream Ray Tracing"
    NULL_PASS "frames=5 draws=[1-9][0-9]* traced=off reflections=off light=off"
    WARP
    ${traced_views}
)
