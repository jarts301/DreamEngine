# Graphics for PCs: the forward_hd renderer's ambient occlusion, temporal anti-aliasing, light in fog,
# decals, a lamp that shines through a picture, color grading, upscaling and pictures between frames,
# each turned on and off with a key.
# See docs/guides/pc-graphics.md.
# The checks' upscaler, but for the view that has the other.
set(UPSCALER "fsr")
# The checks show the frames themselves, which with Vulkan and Direct3D each come after a picture made between two,
# and the view shows those pictures.
set(ONLY_GENERATED false)
dream_add_feature_sample(graphics_hd
    SOURCES src/graphics_hd.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.graphicshd
    DISPLAY_NAME "Dream Graphics HD"
    NULL_PASS "frames=5 draws=[1-9][0-9]* occlusion=on anti_aliasing=on fog_light=on decals=on pattern=on grading=on scale=0.67 frame_generation=on upscaled=on generated=off"
    WARP
    VIEWS
        "temporal|UPSCALER=temporal"
        "between|ONLY_GENERATED=true"
)
