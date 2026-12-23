# The renderer's shaders come with it: a game that lists 'forward' gets them compiled for each of its
# graphics backends' formats.
dream_add_module(renderer forward
    SOURCES src/forward_renderer.cpp
    SHADERS
        shaders/forward.slang
        shaders/forward_masked.slang
        shaders/forward_skinned.slang
        shaders/forward_masked_skinned.slang
        shaders/forward_light_shadows.slang
        shaders/forward_masked_light_shadows.slang
        shaders/forward_skinned_light_shadows.slang
        shaders/forward_masked_skinned_light_shadows.slang
        shaders/forward_fog.slang
        shaders/forward_masked_fog.slang
        shaders/forward_fog_light_shadows.slang
        shaders/forward_masked_fog_light_shadows.slang
        shaders/shadow.slang
        shaders/shadow_masked.slang
        shaders/shadow_skinned.slang
        shaders/shadow_masked_skinned.slang
        shaders/shadow_clear.slang
        shaders/tonemap.slang
        shaders/sky.slang
        shaders/bloom_down.slang
        shaders/bloom_up.slang
        shaders/debug_lines.slang
        shaders/particles.slang
        shaders/trails.slang
        shaders/trails_gpu.slang
        shaders/sky_fog.slang
        shaders/particles_fog.slang
        shaders/trails_fog.slang
        shaders/trails_gpu_fog.slang
        shaders/sprites.slang
        shaders/ui.slang
        shaders/color_filter.slang
    # The game's material shaders are compiled through these (ADR 0143).
    MATERIAL_VERTEX_SHADERS
        shaders/forward.slang
        shaders/forward_skinned.slang
        shaders/material_shadow.slang
        shaders/material_shadow_skinned.slang
    MATERIAL_FRAGMENT_SHADERS
        shaders/forward.slang
        shaders/forward_masked.slang
        shaders/forward_light_shadows.slang
        shaders/forward_masked_light_shadows.slang
        shaders/forward_fog.slang
        shaders/forward_masked_fog.slang
        shaders/forward_fog_light_shadows.slang
        shaders/forward_masked_fog_light_shadows.slang
        shaders/material_shadow.slang
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_renderer_forward_tests
        SOURCES
            tests/test_main.cpp
            tests/forward_renderer_test.cpp
        LIBRARIES
            dream::module_renderer_forward
    )
endif()
