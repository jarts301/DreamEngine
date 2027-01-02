# GLOBAL because every game's build needs EnTT's headers, and those are in other directories.
find_package(EnTT CONFIG REQUIRED GLOBAL)
find_package(Stb REQUIRED)
find_path(DREAM_CGLTF_INCLUDE_DIR cgltf.h REQUIRED)

add_library(dream_runtime STATIC
    src/app.cpp
    src/asset_manager.cpp
    src/acoustics.cpp
    src/animation.cpp
    src/achievements.cpp
    src/ads.cpp
    src/analytics.cpp
    src/audio.cpp
    src/baked_light.cpp
    src/behaviors.cpp
    src/conversation.cpp
    src/billing.cpp
    src/cloud_saves.cpp
    src/cinematics.cpp
    src/consent.cpp
    src/crash_reports.cpp
    src/crash_uploads.cpp
    src/debug_lines.cpp
    src/environment.cpp
    src/event_bus.cpp
    src/faces.cpp
    src/follow_camera.cpp
    src/hits.cpp
    src/hot_reload.cpp
    src/input_actions.cpp
    src/interactions.cpp
    src/inverse_kinematics.cpp
    src/leaderboards.cpp
    src/light_baking.cpp
    src/level.cpp
    src/shape_surface.cpp
    src/sight.cpp
    src/skies.cpp
    src/plants.cpp
    src/water.cpp
    src/world_memory.cpp
    src/display.cpp
    src/graphics_quality.cpp
    src/settings_menu.cpp
    src/subtitles.cpp
    src/on_screen_keyboard.cpp
    src/color_filter.cpp
    src/localization.cpp
    src/material_files.cpp
    src/material_shader.cpp
    src/memory_budget.cpp
    src/memory_guard.cpp
    src/model_images.cpp
    src/model_loader.cpp
    src/model_parse.cpp
    src/connection_gate.cpp
    src/encrypted_transport.cpp
    src/network.cpp
    src/reconnecting_transport.cpp
    src/relay.cpp
    src/music.cpp
    src/navigation.cpp
    src/online_services.cpp
    src/replication.cpp
    src/rollback.cpp
    src/anti_cheat.cpp
    src/particles.cpp
    src/perception.cpp
    src/ragdolls.cpp
    src/swinging.cpp
    src/physics_2d.cpp
    src/physics_3d.cpp
    src/pipeline_cache.cpp
    src/player_account.cpp
    src/presence.cpp
    src/profiling.cpp
    src/program.cpp
    src/program_info.cpp
    src/renderer.cpp
    src/saves.cpp
    src/resource_monitor.cpp
    src/prefab.cpp
    src/scene_document.cpp
    src/scene_loader.cpp
    src/screenshot.cpp
    src/sprites.cpp
    src/tile_map_files.cpp
    src/streamed_textures.cpp
    src/texture.cpp
    src/ui.cpp
    src/virtual_file_system.cpp
    src/world.cpp
)
add_library(dream::runtime ALIAS dream_runtime)

target_include_directories(dream_runtime PUBLIC include)
target_include_directories(dream_runtime SYSTEM PRIVATE
    ${Stb_INCLUDE_DIR} ${DREAM_CGLTF_INCLUDE_DIR})
target_link_libraries(dream_runtime PUBLIC
    dream::core dream::interface_platform dream::interface_rhi dream::interface_physics2d
    dream::interface_physics3d dream::interface_audio dream::interface_ui
    dream::interface_debug_ui dream::interface_profiler dream::interface_renderer
    dream::interface_mesh_clusterer dream::interface_mesh_simplifier dream::interface_tangent_generator
    dream::interface_input_device dream::interface_animation dream::interface_particles
    dream::interface_crash_upload dream::interface_texture_decoder dream::interface_asset_source
    dream::interface_tile_map_format dream::interface_achievements dream::interface_billing
    dream::interface_cloud_saves dream::interface_leaderboards dream::interface_presence
    dream::interface_ads dream::interface_save_storage dream::interface_localization
    dream::interface_benchmark dream::interface_consent dream::interface_analytics
    dream::interface_net_crypto
    dream::interface_online_services
    dream::interface_player_account
    dream::interface_net_transport
    dream::interface_net_replication
    dream::interface_net_rollback
    dream::interface_anti_cheat
    dream::interface_vibration
    dream::interface_camera_rig
    dream::interface_cinematics
    dream::interface_level_streaming
    dream::interface_light_baker
    dream::interface_texture_streaming
    dream::interface_vegetation
    dream::interface_visibility
    dream::interface_water
    dream::interface_world_state
    dream::interface_interaction
    dream::interface_inverse_kinematics
    dream::interface_ragdoll
    dream::interface_shape_keys
    dream::interface_sky
    dream::interface_spring_bones
    dream::interface_acoustics
    dream::interface_music
    dream::interface_navigation
    dream::interface_perception
    dream::interface_behavior
    dream::interface_dialogue
    dream::interface_animation_graph
    dream::interface_hit_detection
    dream::interface_frame_generation
    dream::interface_ray_scene
    dream::interface_upscaler
    EnTT::EnTT)
dream_configure_target(dream_runtime)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_runtime_tests
        SOURCES
            tests/test_main.cpp
            tests/animation_test.cpp
            tests/app_test.cpp
            tests/asset_manager_test.cpp
            tests/audio_test.cpp
            tests/cinematics_test.cpp
            tests/consent_test.cpp
            tests/color_filter_test.cpp
            tests/crash_reports_test.cpp
            tests/crash_uploads_test.cpp
            tests/baked_light_test.cpp
            tests/environment_test.cpp
            tests/plants_test.cpp
            tests/water_test.cpp
            tests/event_bus_test.cpp
            tests/gamepad_test.cpp
            tests/vibration_test.cpp
            tests/heap_counting_test.cpp
            tests/pipeline_cache_test.cpp
            tests/input_actions_test.cpp
            tests/particles_test.cpp
            tests/sprites_test.cpp
            tests/tile_map_files_test.cpp
            tests/sprite_atlas_test.cpp
            tests/memory_budget_test.cpp
            tests/model_images_test.cpp
            tests/model_loader_test.cpp
            tests/encrypted_transport_test.cpp
            tests/network_test.cpp
            tests/connection_gate_test.cpp
            tests/reconnecting_transport_test.cpp
            tests/relay_direct_test.cpp
            tests/relay_test.cpp
            tests/online_services_test.cpp
            tests/relevance_test.cpp
            tests/replication_test.cpp
            tests/rollback_test.cpp
            tests/anti_cheat_test.cpp
            tests/physics_test.cpp
            tests/faces_test.cpp
            tests/follow_camera_test.cpp
            tests/hits_test.cpp
            tests/interactions_test.cpp
            tests/inverse_kinematics_test.cpp
            tests/ragdolls_test.cpp
            tests/swinging_test.cpp
            tests/skies_test.cpp
            tests/light_baking_test.cpp
            tests/acoustics_test.cpp
            tests/music_test.cpp
            tests/navigation_test.cpp
            tests/perception_test.cpp
            tests/behaviors_test.cpp
            tests/conversation_test.cpp
            tests/level_test.cpp
            tests/sight_test.cpp
            tests/profiling_test.cpp
            tests/renderer_test.cpp
            tests/prefab_test.cpp
            tests/scene_document_test.cpp
            tests/scene_loader_test.cpp
            tests/screenshot_test.cpp
            tests/display_test.cpp
            tests/graphics_quality_test.cpp
            tests/localization_test.cpp
            tests/saves_test.cpp
            tests/store_services_test.cpp
            tests/streamed_textures_test.cpp
            tests/texture_test.cpp
            tests/ui_test.cpp
            tests/virtual_file_system_test.cpp
            tests/world_test.cpp
            # Profiled games count their allocations with this, so the tests run on top of it too.
            entry/heap_counting.cpp
        LIBRARIES
            dream::runtime
    )
    # For what the runtime keeps to itself, such as pipeline_cache.h.
    target_include_directories(dream_runtime_tests PRIVATE src)

    # Runs a game out of memory under a limit the program sets on itself, which can't be lifted,
    # so it is a program of its own.
    dream_add_test(dream_runtime_memory_exhaustion_test
        SOURCES
            tests/memory_exhaustion_test.cpp
        LIBRARIES
            dream::runtime
    )
endif()
