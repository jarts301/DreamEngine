# The forward renderer, built with DREAM_FORWARD_HD, for PCs and consoles (ADR 0163): forward_plus's
# many lights, with ambient occlusion, temporal anti-aliasing, fog that lights shine into, decals,
# patterns in spot lights and color grading (ADR 0164 to 0166). The same source as 'forward', and its
# shaders but for the lit ones, which this has its own of, and its own passes'.
set(forward_dir "${CMAKE_CURRENT_SOURCE_DIR}/../forward")
dream_add_module(renderer forward_hd
    SOURCES ${forward_dir}/src/forward_renderer.cpp
    SHADERS
        shaders/hd_forward.slang
        shaders/hd_forward_masked.slang
        shaders/hd_forward_skinned.slang
        shaders/hd_forward_masked_skinned.slang
        shaders/hd_forward_light_shadows.slang
        shaders/hd_forward_masked_light_shadows.slang
        shaders/hd_forward_skinned_light_shadows.slang
        shaders/hd_forward_masked_skinned_light_shadows.slang
        shaders/hd_forward_fog.slang
        shaders/hd_forward_masked_fog.slang
        shaders/hd_forward_fog_light_shadows.slang
        shaders/hd_forward_masked_fog_light_shadows.slang
        ${forward_dir}/shaders/shadow.slang
        ${forward_dir}/shaders/shadow_masked.slang
        ${forward_dir}/shaders/shadow_skinned.slang
        ${forward_dir}/shaders/shadow_masked_skinned.slang
        ${forward_dir}/shaders/shadow_clear.slang
        ${forward_dir}/shaders/sky.slang
        ${forward_dir}/shaders/bloom_down.slang
        ${forward_dir}/shaders/bloom_up.slang
        ${forward_dir}/shaders/debug_lines.slang
        ${forward_dir}/shaders/particles.slang
        ${forward_dir}/shaders/trails.slang
        ${forward_dir}/shaders/trails_gpu.slang
        shaders/hd_sky_fog.slang
        shaders/hd_particles_fog.slang
        shaders/hd_trails_fog.slang
        shaders/hd_trails_gpu_fog.slang
        ${forward_dir}/shaders/sprites.slang
        ${forward_dir}/shaders/ui.slang
        ${forward_dir}/shaders/color_filter.slang
        shaders/hd_prepass.slang
        shaders/hd_prepass_masked.slang
        shaders/hd_prepass_skinned.slang
        shaders/hd_prepass_masked_skinned.slang
        shaders/hd_forward_clusters.slang
        shaders/hd_prepass_clusters.slang
        shaders/hd_prepass_masked_clusters.slang
        shaders/hd_ambient_occlusion.slang
        shaders/hd_ambient_occlusion_blur.slang
        shaders/hd_shadow_rays.slang
        shaders/hd_shadow_blur_rays.slang
        shaders/hd_skin_rays_compute.slang
        shaders/hd_ray_surface_rays.slang
        shaders/hd_mirror_rays.slang
        shaders/hd_mirror_sum_rays.slang
        shaders/hd_light_rays.slang
        shaders/hd_light_sum_rays.slang
        shaders/hd_light_smooth_rays.slang
        shaders/hd_bounces_rays.slang
        shaders/hd_temporal.slang
        shaders/hd_last_scene.slang
        shaders/hd_fog_light.slang
        shaders/hd_fog_sum.slang
        shaders/hd_decal_color.slang
        shaders/hd_decal_surface.slang
        shaders/hd_light_pattern.slang
        shaders/hd_crowd_draws_compute.slang
        shaders/hd_crowd_compute.slang
        shaders/hd_water.slang
        shaders/hd_water_fog.slang
        shaders/hd_tonemap.slang
    # The game's material shaders are compiled through these (ADR 0143).
    MATERIAL_VERTEX_SHADERS
        shaders/hd_forward.slang
        shaders/hd_forward_skinned.slang
        ${forward_dir}/shaders/material_shadow.slang
        ${forward_dir}/shaders/material_shadow_skinned.slang
        shaders/hd_prepass.slang
        shaders/hd_prepass_masked.slang
        shaders/hd_prepass_skinned.slang
        shaders/hd_prepass_masked_skinned.slang
    MATERIAL_FRAGMENT_SHADERS
        shaders/hd_forward.slang
        shaders/hd_forward_masked.slang
        shaders/hd_forward_light_shadows.slang
        shaders/hd_forward_masked_light_shadows.slang
        shaders/hd_forward_fog.slang
        shaders/hd_forward_masked_fog.slang
        shaders/hd_forward_fog_light_shadows.slang
        shaders/hd_forward_masked_fog_light_shadows.slang
        ${forward_dir}/shaders/material_shadow.slang
        shaders/hd_prepass.slang
        shaders/hd_prepass_masked.slang
)
target_compile_definitions(dream_module_renderer_forward_hd PRIVATE DREAM_FORWARD_HD)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_renderer_forward_hd_tests
        SOURCES
            ${forward_dir}/tests/test_main.cpp
            tests/forward_hd_test.cpp
        LIBRARIES
            dream::module_renderer_forward_hd
    )
    target_include_directories(dream_renderer_forward_hd_tests PRIVATE ${forward_dir}/tests)
endif()
