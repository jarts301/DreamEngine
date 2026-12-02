# Compute: a compute shader fills a grid of colored cells in a storage buffer, and a draw over the
# window reads them back, through the graphics interface alone (ADR 0064).
dream_add_feature_sample(compute
    SOURCES src/compute.cpp
    SHADERS shaders/cells_compute.slang shaders/cells.slang
    APPLICATION_ID org.dreamengine.compute
    DISPLAY_NAME "Dream Compute"
    NULL_PASS "frames=5 dispatches=5"
    WARP
)
