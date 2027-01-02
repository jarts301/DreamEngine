# Samples

Sample games, written in C++20 and identical on every platform. Samples use the engine's public API
and never include platform or backend headers.

Each feature that can be seen has a sample of its own, small enough to read in one sitting: a
scene file for what the feature needs, and a short game that does only what the scene can't say.
Those that draw compare a picture with a reference on all five PC graphics backends, and on WARP in
CTest. The roadmap lists the samples [by phase](../docs/roadmap.md#samples-by-phase), and names the
ones that show each feature.

| Feature sample | Shows | Guide |
|---|---|---|
| [materials](materials) | Plastic and metal from mirror-smooth to fully rough, a normal-mapped wall, gold, blended glass, a cut-out fence and a glowing lamp | [Materials](../docs/guides/materials.md) |
| [material_shaders](material_shaders) | The game's own shaders on shared models: leaves in the scene's wind, dissolving crates, light around a character and a rippling pool | [Material shaders](../docs/guides/material-shaders.md) |
| [lights](lights) | 240 colored point lights circling over a courtyard at night and spot lights sweeping it, the pillars casting their shadows, and a lantern whose shadows fall every way, with `forward_plus` | [Lighting](../docs/guides/lighting.md) |
| [compute](compute) | A grid of colored cells filled by a compute shader in a storage buffer and drawn over the window, through the graphics interface alone | [Compute](../docs/guides/compute.md) |
| [shadows](shadows) | A low sun turning over a long avenue, shadowed to 60 m in four cascades, with a cut-out fence's lattice in its shadow | [ADR 0029](../docs/adr/0029-directional-shadows.md) |
| [environment](environment) | Spheres lit and reflecting an HDR sky, glowing lamps with bloom, and day, dusk and night | [Environment](../docs/guides/environment.md) |
| [fog](fog) | A clearing in a valley of trees, in mist, in haze, in a low sun, or clear, over its water, glass, fires and sky | [Fog](../docs/guides/fog.md) |
| [particles](particles) | A campfire of flipbook flames from an effect file, a fountain, sparkles, snow, explosions of streaking sparks set off from code, a comet with a trail, and a low mist fading into the ground with soft particles | [Particles](../docs/guides/particles.md) |
| [gpu_particles](gpu_particles) | About 40,000 particles moved by compute shaders with the `gpu` module: a great fountain, sparkles, heavy snow, a campfire and bursts of 3,000 streaking sparks | [Particles](../docs/guides/particles.md) |
| [animation](animation) | Skinned tentacles playing clips at different speeds, backward, once, and fading between clips | [Animation](../docs/guides/animation.md) |
| [characters](characters) | Walkers lapping an oval, carried on by their clips' root motion with their feet planted, kicking up dust at each footstep event, and one idling; `[demo] crowd = N` adds N walkers in rows | [Animation](../docs/guides/animation.md) |
| [forest](forest) | 6,600 trees and rocks in a few dozen draws: instancing, culling, and levels of detail made at build time | [ADR 0032](../docs/adr/0032-instancing-and-lods.md) |
| [physics](physics) | Dominoes, a Newton's cradle on distance joints, a hinged gate, bouncy balls in a sensor, a laser of ray casts, and balls thrown where you click | [ADR 0011](../docs/adr/0011-physics.md) |
| [third_person](third_person) | A person of plain shapes in a yard with stairs, a ramp, a doorway, a lift and crates to push: walking, running, jumping and crouching, with the camera over the shoulder, aiming, or turning around them and locked on to a post | [Characters and cameras](../docs/guides/characters.md) |
| [places](places) | Four rooms of plain shapes in a row, each a scene that loads and unloads as a person walks through them, behind doors that open once the next room is there. Rooms out of sight aren't drawn, and each stays as it was left, with a lamp to switch and a ball to take. The rooms' lamps are copies of one prefab | [Levels](../docs/guides/levels.md), [The editor](../docs/guides/editor.md) |
| [combat](combat) | A walker whose clips an animation graph blends, with a plain bar for a sword in its hand, and three dummies that flash where it hits them, one behind a wall that stops it. It swings with the arms of its walk, as it has no attack of its own | [Fighting](../docs/guides/fighting.md) |
| [enemies](enemies) | A house with a door, and two guards who walk their rounds, look into what they hear, chase the hero around walls, search where they lost them and go back. Running is loud, and the door can be closed. The models are the walker and plain boxes, and an attack swings the arms of its walk, as it has no clip of its own yet | [Enemies](../docs/guides/enemies.md), ADRs [0177](../docs/adr/0177-navigation.md) to [0179](../docs/adr/0179-behavior.md) |
| [dialogue](dialogue) | A keeper beside a lamp that is out: what the player answers lights it. In English and Spanish, which a key changes. Its text is a placeholder, marked `[PH]` | [Conversations](../docs/guides/dialogue.md) |
| [cinematics](cinematics) | A visitor walks up to a keeper at night, they talk, and a lamp comes on: shots, moves, lines, a light and a sound from one file. P plays it again, and K skips it. Its text is a placeholder, marked `[PH]` | [Cinematics](../docs/guides/cinematics.md) |
| [faces](faces) | A plain ball that takes shapes as a face does, with keys, and blinks, and two tentacles on a moving beam, of which one swings as hair would. E turns the wind on. The ball is made in code and stands in for a head, as the engine has no face yet | [Faces, hair and cloth](../docs/guides/faces.md), ADRs [0198](../docs/adr/0198-shape-keys.md) and [0199](../docs/adr/0199-swinging-joints.md) |
| [skies](skies) | A field of stones under a sky that follows the sun, from day to night, as keys turn the time. Mist drifts over it in patches, lies thick in one place, and a glowing wisp of it goes around the stones | [Skies](../docs/guides/sky.md), [Fog](../docs/guides/fog.md), ADRs [0185](../docs/adr/0185-skies.md) and [0186](../docs/adr/0186-fog-in-patches.md) |
| [rooms](rooms) | A hall of plain shapes that the sun shines into through a window, and a den behind it with a lamp behind a screen. The light that goes on from there was baked, with a picture of each room for a metal ball to mirror, and the polished floor mirrors what is on the screen. A crate goes from one room to the other and is lit by both. Keys turn each off, and bake the light again | [Light for rooms](../docs/guides/baked-light.md), ADRs [0187](../docs/adr/0187-baked-light.md) and [0188](../docs/adr/0188-reflections-from-the-screen.md) |
| [nature](nature) | A lake among hills, with a raft, a crate and a buoy that float on its waves. Trees, bushes and stones cover the hills, over 9,000 in all, and the graphics card chooses which to draw. Keys take the plants away and turn a breeze into a storm. The hills and plants are the forest sample's rock, trunk and leaves, as the engine has no other plants. With `vulkan` and `directx12`, on cards that have mesh shaders, the hills are drawn in clusters | [Nature](../docs/guides/nature.md), ADRs [0190](../docs/adr/0190-indirect-draws.md) to [0194](../docs/adr/0194-mesh-shaders.md) |
| [texture_streaming](texture_streaming) | A hall of crates, brick walls and fences whose textures are in memory only as sharp as the camera sees them. Walk down it, and the log tells what they take. The samples' textures are tiny, so its budget is 90 KB | [Texture streaming](../docs/guides/texture-streaming.md), ADR [0195](../docs/adr/0195-texture-streaming.md) |
| [bodies](bodies) | Four people on stairs, a slope and the floor, whose feet stand on what is under them and whose heads turn to a ball that floats by. They fall limp when they are shoved, and get up again; the hero can fall too, and a key turns the fitting off to compare. The models are the walker and plain boxes, and nobody has a clip for getting up yet, so they swing up | [Bodies that fit the ground](../docs/guides/bodies.md), ADRs [0183](../docs/adr/0183-inverse-kinematics.md) and [0184](../docs/adr/0184-ragdolls.md) |
| [acoustics](acoustics) | A house with a radio in a small room, behind a door that muffles it, and a clock in a bare hall that echoes. Lines show from where each sound is heard. Music can take the radio's place, louder at a run, and all of the world can be muffled at once. The sounds are the samples' own, and the music has a single layer, as the engine has no other music | [Sound](../docs/guides/sound.md), ADRs [0180](../docs/adr/0180-sound-groups-effects-and-echo.md) to [0182](../docs/adr/0182-layered-music.md) |
| [graphics_hd](graphics_hd) | A corner of a yard at dusk, with crates, steps, a fence, a walker and a rolling ball, drawn for PCs with `forward_hd`: ambient occlusion, temporal anti-aliasing, a lamp that shines into the mist through a picture, decals, color grading, an upscaler that adds up frames for a scene drawn smaller, and pictures between frames with `vulkan`, `directx12` and `directx`, each turned on and off with a key. Its `temporal_` checks have that upscaler, and the others `fsr`; its `between_` checks show only the pictures between frames | [Graphics for PCs](../docs/guides/pc-graphics.md) |
| [ray_tracing](ray_tracing) | A courtyard in the late sun with two lamps, whose shadows are found by rays on graphics cards that trace them, with `vulkan` and `directx12`: sharp where they start and softer farther on; and a closed room that the sun gets into through a gap, lit by what its walls throw back, with balls that mirror it. Keys turn shadows, reflections and light by rays off and on, and draw the scene smaller, which an upscaler makes larger. Its `rays_` and `room_` checks need such a card | [Graphics for PCs](../docs/guides/pc-graphics.md#ray-tracing), ADRs [0200](../docs/adr/0200-ray-scenes.md), [0201](../docs/adr/0201-shadows-by-rays.md) and [0202](../docs/adr/0202-reflections-and-light-by-rays.md) |
| [input](input) | A ball moved by keys, sticks, triggers or a finger, which shakes the gamepad or the phone as it bumps into the edge, and a panel showing each action's state and strength | [Input](../docs/guides/input.md) |
| [display](display) | Frame rates with vsync on and off and, on desktops, the window borderless, full screen and windowed; run by hand, as it takes the screen for a few seconds | [ADR 0099](../docs/adr/0099-display-modes.md) |
| [localization](localization) | Text in English, Spanish and Polish from gettext's `.po` files, starting in the system's language; printed, not drawn | [ADR 0098](../docs/adr/0098-localization.md) |
| [saves](saves) | A save upgraded from an old format, read from its older copy when the latest is damaged, and downloaded from the `local` cloud; printed, not drawn | [ADR 0097](../docs/adr/0097-saves.md) |
| [stores](stores) | Achievements, billing, leaderboards, cloud saves, presence and ads with the engine's `local` backends; printed, not drawn | [ADR 0094](../docs/adr/0094-store-services.md), [0095](../docs/adr/0095-leaderboards-and-cloud-saves.md), [0096](../docs/adr/0096-presence-and-ads.md) |
| [privacy](privacy) | The player's consent, analytics events and ads that follow it, with the engine's local backends; printed, not drawn. Its `services` variant, with PostHog and Sentry, is packaged for Apple to check the privacy manifest and where crash reports go | [ADR 0108](../docs/adr/0108-consent-and-analytics.md), [0109](../docs/adr/0109-privacy-on-each-platform.md) |
| [settings_menu](settings_menu) | The engine's settings menu from a title screen: display mode, resolution, vsync, volumes and language, kept between runs | [ADR 0101](../docs/adr/0101-settings-menu.md) |
| [accessibility](accessibility) | Text the player sizes, and a conversation in subtitles, with their rows in the settings menu | [ADR 0102](../docs/adr/0102-text-size-and-subtitles.md) |
| [color_vision](color_vision) | Ripe and unripe fruit in colors color-blind players confuse, the filters that set them apart, and the view those players have | [ADR 0103](../docs/adr/0103-color-filters.md) |
| [text_fields](text_fields) | A card to fill in with the system's keyboard on phones, which suits each field and keeps it in sight, or with the engine's own by gamepad, mouse or touch | [ADR 0104](../docs/adr/0104-on-screen-keyboards.md) |
| [quality](quality) | Quality presets, the engine's own choice from how fast it measures the GPU to be, and a limit on frames a second | [ADR 0105](../docs/adr/0105-graphics-quality.md) |
| [ui](ui) | A title menu, settings with sliders and switches, and a HUD with health, score and timer, in RML and RCSS, over crates that spin under a finger or the mouse | [ADR 0012](../docs/adr/0012-audio-and-ui.md) |
| [platformer](platformer) | A 2D platformer: a tile map level with collisions, parallax hills and clouds, animated tiles, a 9-slice sign, an animated pixel-art hero moved by Box2D, coins and a following camera, on keyboard, gamepad and touch | [2D games](../docs/guides/sprites.md) |
| [top_down](top_down) | A top-down 2D garden made in the Tiled map editor: its layers, animated water, solid tiles and objects read by the `tiled` module, and a gardener who walks among trees sorted by height, drawn by the `sprites` renderer for 2D alone | [2D games](../docs/guides/sprites.md) |

Games and checks that use many features together:

| Sample | Shows |
|---|---|
| [arcade_duo](arcade_duo) | The arcade for two players on one network: one hosts, the other finds the match and joins, and each scores the crates their own balls knock first. The host runs the physics, and the runtime's `Replication` sends the guest what changed thirty times a second; the guest sees the crates move smoothly and its own throws at once. Players can also both join its dedicated server, `dream_arcade_duo_server`, by address, or pick "Play online" and be put on a free one through Nakama, or "With a friend": choose a name, add friends, and meet in a lobby that starts on a server together, or on the relay when none is free ([Online services](../docs/guides/online-services.md)). "Host online" opens a room on the relay and shows its code, which the other player types into the address field to join ([Networking](../docs/guides/networking.md#through-a-relay)). Its checks play both ends in one program, through memory and through ENet, a server with two guests on the server's modules, and a match found through the `local` online services, under 75 ms of simulated latency and 5% loss, and compare the guests' crates with the host's. Its host checks every throw's origin, direction and timing ([Security](../docs/guides/security.md)), and one check has a guest that cheats in five ways beside an honest one: the server refuses each cheat and disconnects the cheater, telling it why, and bans its account, while the honest guest plays on. Another plays two guests who become friends and meet in a lobby, which the server verifies, and three more play through a relay in the program: by a room's code, by a lobby with no free server, and by the relay the online services hand out for a region, whose codes start with its own letter ([Hosting](../docs/guides/hosting.md)). A player who drops comes back to the match by itself, with a countdown shown meanwhile ([Networking](../docs/guides/networking.md#when-a-player-drops)), and three checks drop the guest, the host, and the guest through the relay, for three seconds in the middle of a match. Its `versions` check gives the guest version 0.9 against a host on 1.0: the host turns it away, saying the guest should update, and the online services, which take 1.0 or newer, tell it to update ([Networking](../docs/guides/networking.md#game-versions)). "Your player", in its standings, keeps the player for another device by a recovery code or a linked account, and deletes them; its `accounts` check does it on three devices in one program ([Online services](../docs/guides/online-services.md#getting-a-player-back-on-another-device)) |
| [rollback_duel](rollback_duel) | A duel for two players kept alike by rollback ([Rollback](../docs/guides/rollback.md)): each player's program runs the whole fight from both players' inputs, guessing the other's until they come and playing the frames since again when a guess was wrong. The fight is integers and fixed-point numbers, drawn with plain rectangles; one player hosts and the other joins on this network or at an address, or one practises alone. Its checks play both players at 150 ms and 5% loss, through memory and over ENet, and compare the two fights to the frame, one makes a fight drift on purpose for the checksums to find, and one drops a player for three seconds in the middle: the fight waits, and goes on alike |
| [arcade_demo](arcade_demo) | A small game using everything: physics, music and sounds, a HUD and menu, ImGui debug tools, and on PC a profile of each run, a memory budget and a crash you can switch on to try crash reports. Its checks run it with Jolt, miniaudio and RmlUi, and again with impulse, PortAudio and markup |
| [toppler](toppler) | The first complete game, a physics puzzle: knock every gold crate down within each level's throws, earning stars, with progress saved |
| [render_demo](render_demo) | Every rendering feature in one yard, drawn from a scene file |
| [physics_demo](physics_demo) | 3D and 2D physics from scene files, with shooting, sensors, joints and debug shapes; a scripted run checks the simulation with Jolt and Box2D and with impulse and Chipmunk |
| [scene_demo](scene_demo) | Scenes in TOML files, built from components, using shared assets and events, each scene shipped in a bundle of its own |
| [hello_game](hello_game) | A complete game on PC and Android: window, lifecycle, files and input actions. Checks run it with the profiler, SDL3 and a crash |
| [cube](cube) | A spinning cube drawn through the graphics interface alone, with Slang shaders, on every backend |
| [render_targets](render_targets) | Render targets through the graphics interface alone: a shadow map, a float color target, and a copy to the window |
| [template](template) | The project template that `dream new` copies, from `templates/game`, built and run here so the engine's tests catch a change that breaks new games |

## Making a feature sample

[ADR 0051](../docs/adr/0051-feature-samples.md) records why each feature has a sample, and how.
[cmake/FeatureSample.cmake](cmake/FeatureSample.cmake) builds a feature sample and its checks from
two files: `dream.toml`, the game's own configuration, and `tests/check.toml.in`, the checks', with
`@RHI@`, `@RHI_TABLE@`, `@SCREENSHOT@` and `@QUIT_AFTER@` filled in for each graphics backend:

```cmake
dream_add_feature_sample(lights
    SOURCES src/lights.cpp
    ASSETS assets ../assets
    APPLICATION_ID org.dreamengine.lights
    DISPLAY_NAME "Dream Lights"
    NULL_PASS "frames=5 draws=[1-9][0-9]* lights=24[0-9] dropped=0"
    WARP
)
```

A check holds everything that moves at one moment, from a setting under `[demo]`, so its picture is
the same every run. The first run without a reference saves its picture beside the program and
fails; copy it to `tests/reference/screenshots/<name>.png` once it looks right. The 3D samples share
the orbiting camera in [common/sample_camera.h](common/sample_camera.h).

The checks for each graphics backend, `dream_<name>_<backend>_check`, need a GPU. Configuring with
`-DDREAM_BUILD_GPU_CHECKS=OFF`, as CI does for pull requests, leaves them out of a build of everything
([ADR 0153](../docs/adr/0153-full-checks-before-a-stable.md)); `--target` still builds one.

The models and sounds in [assets](assets) are shared by the samples, and generated by
[tools/make_sample_models.py](../tools/make_sample_models.py) and
[tools/make_sample_sounds.py](../tools/make_sample_sounds.py); [assets_3d](assets_3d) holds what
only the 3D samples share, the sky, the smoke, the flame flipbook, the campfire effect and the
feature samples' spheres and lamps, from
[tools/make_environment.py](../tools/make_environment.py),
[tools/make_particle_textures.py](../tools/make_particle_textures.py) and
[tools/make_feature_models.py](../tools/make_feature_models.py), which also makes the forest's trees
and rocks; the platformer's pixel art by
[tools/make_sprite_art.py](../tools/make_sprite_art.py), and the top-down garden's art and first map by
[tools/make_top_down_art.py](../tools/make_top_down_art.py). The fonts are Lato, under the
[SIL Open Font License](assets/fonts/LICENSE-Lato.txt).

The scripts are from before [ADR 0137](../docs/adr/0137-human-made-art.md) and make no new art: a new
sample's art comes from a person, and so will what replaces theirs.
