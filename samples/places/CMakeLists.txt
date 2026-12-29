# Four rooms in a row that load and unload behind their doors while the game runs. See
# docs/guides/levels.md.
dream_add_feature_sample(places
    SOURCES src/places.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.places
    DISPLAY_NAME "Dream Places"
    NULL_PASS "frames=5 area=corridor loaded=corridor,hall,store seen=corridor,store entities=[0-9]+"
    WARP
)
