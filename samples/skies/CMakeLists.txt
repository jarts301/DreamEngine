# A sky worked out from where the sun is, from day to dusk to night, over a field where mist drifts in
# patches, lies in a hollow and follows a path of its own. See docs/guides/sky.md and
# docs/guides/fog.md.
dream_add_feature_sample(skies
    SOURCES src/skies.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.skies
    DISPLAY_NAME "Dream Skies"
    NULL_PASS "frames=5 draws=[1-9][0-9]* skies=1 mist=on"
    WARP
)
