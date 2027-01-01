# Shapes that a model takes, as a face does, and joints that swing, as hair and coats do. See
# docs/guides/faces.md.
dream_add_feature_sample(faces
    SOURCES src/faces.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.faces
    DISPLAY_NAME "Dream Faces"
    NULL_PASS "frames=5 draws=[1-9][0-9]* shaped=1 swung=1"
    WARP
)
