# Runtime

The engine layer that games talk to: the main loop, entities, scenes, assets, events, virtual files,
input actions, the renderer, physics, audio and interfaces. It depends only on interfaces and Core,
and never names a backend. See [ADR 0007](../docs/adr/0007-platform-and-game-loop.md),
[ADR 0009](../docs/adr/0009-world-assets-scenes.md), [ADR 0011](../docs/adr/0011-physics.md) and
[ADR 0012](../docs/adr/0012-audio-and-ui.md).

## Writing a game

Derive from `runtime::Game`, define `runtime::create_game`, and add it with one CMake call:

```cmake
dream_add_game(my_game
    SOURCES src/my_game.cpp
    CONFIG dream.toml
    ASSETS assets
    APPLICATION_ID com.example.mygame   # For Android.
    DISPLAY_NAME "My Game"
)
```

[samples/hello_game](../samples/hello_game/src/hello_game.cpp) is a complete example,
[samples/scene_demo](../samples/scene_demo/src/scene_demo.cpp) adds scenes, assets and events, and
[samples/render_demo](../samples/render_demo/src/render_demo.cpp) draws a scene with the renderer.
For that, list a renderer module, such as `renderer = ["forward"]`, under `[modules.<platform>]`.
See [ADR 0030](../docs/adr/0030-renderer-module.md). Listing a `mesh_simplifier` as well, such as
`mesh_simplifier = ["meshoptimizer"]`, gives models simpler versions for the renderer to draw far
away ([ADR 0032](../docs/adr/0032-instancing-and-lods.md)), and a `mesh_clusterer` splits very detailed ones into
clusters for mesh shaders ([ADR 0194](../docs/adr/0194-mesh-shaders.md)). With a `ray_scene`, `forward_hd` finds
shadows, reflections and light between surfaces by rays on graphics cards that trace them (ADR
[0201](../docs/adr/0201-shadows-by-rays.md) and [0202](../docs/adr/0202-reflections-and-light-by-rays.md)). With a
`texture_streaming` module, `StreamedTextures` keeps their cooked textures only as sharp as the view needs
([ADR 0195](../docs/adr/0195-texture-streaming.md)). Listing a `tangent_generator`, such as
`tangent_generator = ["mikktspace"]`, makes tangents for normal maps on models that have none
([ADR 0033](../docs/adr/0033-pbr-materials-and-normal-maps.md)); the
[materials guide](../docs/guides/materials.md) explains how to make models whose materials look
right. Input comes as named actions from `app.input()`, which `[input.actions]` binds to keys,
pointers and, with `input_device = ["sdl3_gamepad", "null"]` listed, gamepads
([ADR 0035](../docs/adr/0035-gamepads.md), and the [input guide](../docs/guides/input.md)).
`app.vibrate()` shakes a phone, with a `vibration` module listed
([ADR 0155](../docs/adr/0155-vibration-and-system-bars.md)), and `app.set_mouse_captured()` takes the
mouse to turn a camera ([ADR 0159](../docs/adr/0159-mouse-capture.md)).
`runtime::Animation` plays skeletal animation on entities with an `Animator`, which needs
`animation` listed ([ADR 0036](../docs/adr/0036-skeletal-animation.md), and the
[animation guide](../docs/guides/animation.md)). An `AnimatorGraph` beside it blends its clips, which
needs `animation_graph` listed, and `AttachedToJoint` keeps an entity on a joint
([ADR 0161](../docs/adr/0161-animation-graphs.md)). The `point_light` and `spot_light` components light
the scene besides the sun; list `renderer = ["forward_plus", "forward", "null"]` for many of them,
or with `forward_hd` first on PCs ([ADR 0037](../docs/adr/0037-point-and-spot-lights.md), and the
[lighting guide](../docs/guides/lighting.md)). With `forward_hd`, a `Decal` lays a picture over
surfaces, a `ColorGrading` sets the view's colors, a `SpotLight` shines through its `pattern`, and
`scattering` in the `Fog` shows light in it. With `upscaler` listed, a scene drawn smaller than the
window is made larger, by `temporal` with the detail of several frames. With `frame_generation`
listed and `[rhi] frame_pairs = true`, a picture is shown between each two frames, with Vulkan and Direct3D, and with `[rhi] pipeline_cache = true` the app keeps compiled pipelines
between runs ([Graphics for PCs](../docs/guides/pc-graphics.md)).
`runtime::Particles` moves particle effects on
entities with a `ParticleEmitter`, which needs `particles` listed
([ADR 0038](../docs/adr/0038-particles.md), and the [particles guide](../docs/guides/particles.md)).
`dream/runtime/sprites.h` has the 2D camera, sprites, sprite animators and tile maps, which the
renderer draws and its scene components set up ([ADR 0039](../docs/adr/0039-sprites-and-tile-maps.md),
and the [2D games guide](../docs/guides/sprites.md)). An `environment` component
(`dream/runtime/environment.h`) lights the scene from an HDR image
([ADR 0040](../docs/adr/0040-environment-lighting-and-bloom.md), and the
[environment guide](../docs/guides/environment.md)).
[samples/physics_demo](../samples/physics_demo/src/physics_demo.cpp) adds 3D and 2D physics with
`runtime::Physics3D` and `runtime::Physics2D`, which need `physics3d` or `physics2d` listed under
`[modules.<platform>]`. A `Character3D` walks through the level
([ADR 0158](../docs/adr/0158-characters-and-level-collision.md)), and `runtime::FollowCamera`, which
needs `camera_rig` listed, follows it ([ADR 0160](../docs/adr/0160-camera-rigs.md)); both are in the
[characters guide](../docs/guides/characters.md). `runtime::Hits`, which needs `hit_detection` listed,
finds what a `Weapon` hits ([ADR 0162](../docs/adr/0162-hit-detection.md), and the
[fighting guide](../docs/guides/fighting.md)). `runtime::Navigation`, `Perception` and `Behaviors`, which
need `navigation`, `perception` and `behavior` listed, have enemies walk around walls, see, hear and
decide (ADRs [0177](../docs/adr/0177-navigation.md), [0178](../docs/adr/0178-perception.md) and
[0179](../docs/adr/0179-behavior.md), and the [enemies guide](../docs/guides/enemies.md)).
`runtime::Conversation`, which needs `dialogue` listed, has people talk and the player answer
([ADR 0196](../docs/adr/0196-dialogue.md), and the [guide](../docs/guides/dialogue.md)).
`runtime::Cinematics`, which needs `cinematics` listed, plays scenes by themselves, with the camera,
people, lights, sounds and lines of a file
([ADR 0197](../docs/adr/0197-cinematics.md), and the [guide](../docs/guides/cinematics.md)).
`runtime::Skies`, which needs `sky` listed, makes the scene's surroundings from where its sun is
([ADR 0185](../docs/adr/0185-skies.md), and the [sky guide](../docs/guides/sky.md)).
`runtime::LightBaking`, which needs `light_baker` listed, works out the light of a world's rooms and writes
it to files, which a `baked_light` in the scene reads
([ADR 0187](../docs/adr/0187-baked-light.md), and the [guide](../docs/guides/baked-light.md)).
`runtime::Vegetation` and `runtime::Waters`, which need `vegetation` and `water` listed, grow a scene's
`plants` and move its `water` and what `floats` on it (ADRs [0192](../docs/adr/0192-vegetation.md) and
[0193](../docs/adr/0193-water.md), and the [nature guide](../docs/guides/nature.md)).
`runtime::InverseKinematics` and `runtime::Ragdolls`, which need `inverse_kinematics` and `ragdoll`
listed, change poses after their clips: feet that stand on the ground, heads that look at things and
bodies that fall limp (ADRs [0183](../docs/adr/0183-inverse-kinematics.md) and
[0184](../docs/adr/0184-ragdolls.md), and the [bodies guide](../docs/guides/bodies.md)).
`runtime::Faces` and `runtime::SwingingJoints`, which need `shape_keys` and `spring_bones` listed, show
models' expressions, and have hair and cloth swing (ADRs [0198](../docs/adr/0198-shape-keys.md) and
[0199](../docs/adr/0199-swinging-joints.md), and the [guide](../docs/guides/faces.md)).
`runtime::Acoustics` and `runtime::Music`, which need `acoustics` and `music` listed and go with
`runtime::Audio`, have sounds come through doors and echo, and music follow the game (ADRs
[0181](../docs/adr/0181-acoustics.md) and [0182](../docs/adr/0182-layered-music.md), and the
[sound guide](../docs/guides/sound.md)).
A scene may hold copies of prefabs, groups of entities in files of their own, which `SceneLoader` puts in
place ([ADR 0175](../docs/adr/0175-prefabs.md), and the [editor guide](../docs/guides/editor.md#prefabs)).
`AssetManager::load_in_background` and `SceneLoader::load_in_background` load while the game runs
([ADR 0170](../docs/adr/0170-loading-in-the-background.md)), and `runtime::Level`, which needs
`level_streaming` listed, loads and unloads a level's areas around the player
([ADR 0171](../docs/adr/0171-level-streaming.md), and the [levels guide](../docs/guides/levels.md)). `runtime::Sight` tells the renderer
which areas are out of sight ([ADR 0172](../docs/adr/0172-visibility.md)), `WorldMemory` keeps what
happened in them ([ADR 0173](../docs/adr/0173-world-state.md)), and `Interactions` finds what the
player would use ([ADR 0174](../docs/adr/0174-interaction.md)).
[samples/arcade_demo](../samples/arcade_demo/src/arcade_demo.cpp) adds `runtime::Audio`,
`runtime::UserInterface` and `runtime::DebugOverlay`, which need `audio`, `ui` and `debug_ui`
listed the same way.

## Memory

The App watches memory as `[memory]` in the project configuration sets out, and calls
`Game::on_low_memory` when it runs low, on every platform. `App::memory_pressure` tells the level,
and the AssetManager refuses new assets while it is critical. See
[Memory budgets](../docs/reports/memory-budgets.md) and [ADR 0018](../docs/adr/0018-memory-budgets.md).

## Crashes

`run_program` installs a crash handler from `[crash_report]` in the project configuration, so a
crash leaves a report, and on Windows a minidump. `[crash_report] simulate` crashes on purpose to
try it. See [Crash reports](../docs/reports/crash-reports.md) and
[ADR 0019](../docs/adr/0019-crash-reports.md).

## Profiling

A game needs no code to be profiled: listing `profiler` under `[modules.<platform>]` makes
`run_program` start a `runtime::ProfilerSession`, and the runtime's own zones show the main loop and
each system. Frame timing, memory, CPU use and counts such as draw calls are recorded too. Add
the game's own zones and values with the macros in `dream/core/profile.h`. See
[ADR 0015](../docs/adr/0015-profiling.md), [ADR 0016](../docs/adr/0016-profiling-resources.md) and
[Reading profiles](../docs/reports/reading-profiles.md).
