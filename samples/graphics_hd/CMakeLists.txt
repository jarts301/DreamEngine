# Graphics for PCs: the forward_hd renderer's ambient occlusion, temporal anti-aliasing, light in fog,
# decals, a lamp that shines through a picture and color grading, each turned on and off with a key.
# See docs/guides/pc-graphics.md.
# The checks' upscaler, but for the view that has the other.
set(UPSCALER "fsr")
dream_add_feature_sample(graphics_hd
    SOURCES src/graphics_hd.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.graphicshd
    DISPLAY_NAME "Dream Graphics HD"
    NULL_PASS "frames=5 draws=[1-9][0-9]* occlusion=on anti_aliasing=on fog_light=on decals=on pattern=on grading=on scale=0.67 upscaled=on"
    WARP
    VIEWS
        "temporal|UPSCALER=temporal"
)
