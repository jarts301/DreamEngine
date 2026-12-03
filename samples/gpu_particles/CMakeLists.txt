# GPU particles: tens of thousands of particles moved by compute shaders (ADR 0066), from the
# 'gpu' particle module. See docs/guides/particles.md.
dream_add_feature_sample(gpu_particles
    SOURCES src/gpu_particles.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.gpu_particles
    DISPLAY_NAME "Dream GPU Particles"
    NULL_PASS "frames=5 draws=[1-9][0-9]* particles=[1-9][0-9]+"
    WARP
)
