# Texture streaming: a hall whose textures are only as sharp as the camera's distance to them needs,
# in a budget of a few kilobytes. See docs/guides/texture-streaming.md.
#
# The check's picture was taken with every texture whole, so streaming must not be seen in it.
# `little` has too small a budget for that, so all of them are blurrier together.
dream_add_feature_sample(texture_streaming
    SOURCES src/texture_streaming.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.texturestreaming
    DISPLAY_NAME "Dream Texture Streaming"
    NULL_PASS "frames=5 draws=[1-9][0-9]* streamed=[1-9]"
    WARP
    VULKAN_VIEWS "little|budget_mb = 0.03"
)
