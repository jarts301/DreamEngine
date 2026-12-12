# DreamEngine: where it stands, and where it goes next

This document has three parts:
- how a game is made with the engine today, and what kind of game that can be;
- what is missing before a game can be published professionally on Steam, Google Play, the App
  Store and similar stores;
- the plan to close those gaps, including macOS, iOS and online play.

It reflects the repository on 2026-12-08. The plan is a proposal: each phase gets its own decisions
and ADRs when it starts.

## 1. The rule every plan follows: everything is a module

DreamEngine is built so that any capability can be swapped by editing a project's `dream.toml`.
Every feature is an **interface** in `interfaces/`, with one or more **backends** in `modules/`,
always including a `null` backend. The build compiles only the backends a project lists, and the
first one that starts at run time is used ([ADR 0006](adr/0006-module-system.md)).

Only the mandatory core, which every game needs and no game would swap, is not modular:

| Not modular | What it is |
|---|---|
| Core (`core/`) | Logging, assertions, `Result`, math, memory, jobs, configuration, the module registry, crash handling, process statistics |
| Runtime spine (`runtime/`) | The `App` loop, the ECS world (EnTT), the asset manager, events, the virtual file system, scene loading, input actions |
| Build system (`cmake/`) | `dream_add_game`, module selection, shader compilation, asset staging and cooking |

Every new feature in this plan follows that rule: networking, store services, animation, the
editor, analytics and new platforms are each an interface with modules, and a `null` backend
that lets a game run without it. Modules that call proprietary SDKs, such as a store's or a
console's, are written in the games that use them, never in the engine
([ADR 0083](adr/0083-proprietary-sdks-in-game-modules.md)).

### Modular debt, now paid off

A few features grew inside the runtime before this rule was written down. All have since moved
behind interfaces or choices:

| Feature | Was | Now |
|---|---|---|
| Crash reports | Built into Core, writing local files only | Local capture stays in Core; uploading is the `crash_upload` interface: `null`, `sentry`, `backtrace`, sending through the platform (ADR 0043) |
| Texture cooking | Hard-wired to KTX2 and UASTC in the build | A texture cooker per format, chosen in `[cook]` per platform: `ktx2_uastc`, `ktx2_etc1s`, `none`, or a project's own (ADR 0043) |
| Reading cooked textures | libktx linked into every game's runtime | The `texture_decoder` interface: `ktx`, `null`; the build checks a game lists the decoder its cooker needs (ADR 0044) |
| Game UI glue | `runtime/ui.h` over the `ui` interface | Fine as it is: the backends are already modules |

The 3D renderer was the largest of these. It is now the `renderer` interface, with the `forward`
and `null` modules ([ADR 0030](adr/0030-renderer-module.md)).

## 2. Making a game today

### The steps

1. **Make the project** with the SDK's `dream` tool: `dream new my_game` makes `my_game/`, a
   repository of its own that builds the engine through `find_package(DreamEngine)`, from the SDK
   that `DREAM_ENGINE_SDK` names (ADR 0045). Install the SDK with
   `cmake --install <build> --prefix <folder>`, or use a checkout of the engine. The template
   already has steps 2 and 3 done, for a small 3D scene; the engine's own samples are made the same
   way, inside its repository.
2. **Declare the game in CMake:**

   ```cmake
   dream_add_game(my_game
       SOURCES src/my_game.cpp
       CONFIG dream.toml
       ASSETS assets
       APPLICATION_ID com.studio.mygame
       DISPLAY_NAME "My Game"
   )
   ```

   This builds a Windows executable, or on Android a native library and a `<name>_apk` target. It
   compiles the game's Slang shaders for every graphics backend it lists, cooks its textures, stages
   its assets, and on PC adds a `<name>_package` target that writes `assets.pak`.
3. **Write `dream.toml`.** It sets the window, the module lists per platform, input bindings, and
   each system's settings:

   ```toml
   [app]
   name = "MyGame"
   title = "My Game"

   [input.actions]
   jump = ["key:space", "touch"]

   [modules.windows]
   platform = ["sdl3"]
   rhi = ["vulkan", "directx12", "directx", "opengl", "null"]
   renderer = ["forward", "null"]
   mesh_simplifier = ["meshoptimizer", "null"]
   tangent_generator = ["mikktspace", "null"]
   texture_decoder = ["ktx", "null"]    # Reads the textures the build cooks.
   physics3d = ["jolt"]
   audio = ["miniaudio", "null"]
   ui = ["rmlui"]

   [modules.android]
   platform = ["sdl3"]
   rhi = ["vulkan", "opengles", "null"]
   renderer = ["forward", "null"]
   mesh_simplifier = ["meshoptimizer", "null"]
   tangent_generator = ["mikktspace", "null"]
   texture_decoder = ["ktx", "null"]    # Reads the textures the build cooks.
   physics3d = ["jolt"]
   audio = ["miniaudio", "null"]
   ui = ["rmlui"]

   [renderer]
   hdr = "auto"

   [renderer.shadows]
   mode = "auto"
   ```

   Other tables are `[input]`, `[cook]`, `[memory]`, `[hot_reload]`, `[profiler]`, `[crash_report]`
   and `[screenshot]`.
4. **Write the game in C++20.** Subclass `runtime::Game`, return it from `runtime::create_game()`,
   and fill in the hooks you need: `on_start`, `on_update`, `on_fixed_update` (physics),
   `on_render`, `on_stop`, `on_pause`/`on_resume`, the surface events and `on_low_memory`. The `App`
   gives you:
   - the graphics device;
   - the ECS world, and scenes loaded from TOML files, which the editor edits (ADR 0046);
   - assets that hot-reload, and events;
   - input actions, which players can rebind, and files under `assets:/` (read-only) and `user:/`
     (saves);
   - the renderer, 3D and 2D physics, audio, game UI, debug UI and the profiler.
5. **Build and run** with the presets:
   - `windows-debug` and `windows-release`;
   - `macos-debug` and `macos-release`, on a Mac with Apple silicon and the Vulkan SDK;
   - `android-arm64-debug` and `android-arm64-release`, then install the APK with `adb`.
6. **Test** with screenshot checks, which compare a frame with a reference image, and with scripted
   runs on the `null` backends in CTest. Profile with the `timeline` profiler and Perfetto.

**Toppler** (`samples/toppler`) is the complete example: a 10-level physics puzzle with menus,
saved progress, music and settings, built this way and played on PC and phones.

### What a new project can make today

| Area | Available now |
|---|---|
| Platforms | Windows, Android phones (arm64, Android 10 and up), and Macs with Apple silicon, drawing with Vulkan through MoltenVK. Linux builds but is untested. |
| Graphics | Five graphics APIs; the same picture on each. glTF models, static or skinned and animated (with root motion, animation events, crowds drawn together and clips built at build time), with metallic-roughness PBR materials, normal, occlusion and emissive maps, and opaque, cut-out, blended and double-sided surfaces; one directional light with soft cascaded shadows, and point and spot lights, up to 256 with `forward_plus`; lighting from an HDR environment, which shiny surfaces reflect; HDR with PBR Neutral tone mapping and bloom; frustum culling, instancing and levels of detail, made at build time; particles; 2D sprites, sprite-sheet animation and tile maps, with crisp pixel art, parallax backgrounds, 9-slice sprites, sorting by height for top-down games, animated tiles, levels from the Tiled map editor, and atlases packed at build time; debug lines; compute shaders and storage buffers. |
| Textures | PNG cooked at build time by a cooker chosen per platform: KTX2 with UASTC, or the smaller ETC1S, sent to the GPU as BC7 on PC and ASTC on phones; or PNG kept as it is, as for pixel art. |
| Physics | 3D (Jolt or the engine's own impulse solver): bodies, joints, triggers, ray casts. 2D (Box2D or Chipmunk). |
| Audio | WAV, MP3 and FLAC; streamed music; buses with volumes; sounds placed in 3D. |
| Interface | Menus and HUDs written in RML and RCSS (RmlUi or the engine's own `markup`), stepped through with a gamepad or the arrow keys with RmlUi; Dear ImGui for debug tools. |
| Input | Keyboard, mouse, touch and gamepads, bound to named actions in the config, with analog values for sticks and triggers; menus driven by a gamepad; actions rebound by players in a controls screen, and kept. |
| Data | Scenes as TOML; levels from the Tiled map editor; saves and settings written to the user folder. |
| Workflow | Hot reload of shaders, models and textures; profiling; memory budgets; crash reports with stack traces and minidumps, uploaded to Sentry or Backtrace from Windows and Android; screenshot tests. |
| Power | A frame limit, and a lower one on battery, which also asks a phone's display to slow to match. |
| Shipping | Release builds with their symbols kept apart: a PC folder with the executable and `assets.pak`, and an Android APK and App Bundle, signed with the debug key until release signing comes (Phase 15). |

Good fits today: puzzle and physics games, arcade and casual mobile games, 2D platformers and
pixel-art games, top-down 2D games, small 3D scenes with props and animated characters, games
played with a gamepad, prototypes and game jams.

Not yet possible without writing engine code first:
- **Characters:** inverse kinematics, blend trees, facial morph targets and ragdolls (skeletal
  animation with fades between clips, root motion, animation events, crowds and clips built at
  build time exist).
- **Rendering:** reflection probes for interiors (one environment lights the whole scene),
  visual effects beyond particles, very large worlds (culling, instancing and LODs exist, but no
  streaming or spatial structures).
- **2D:** lit sprites (sprites, sprite sheets, atlases, tile maps with collisions, parallax,
  9-slice sprites, animated tiles and Tiled maps exist).
- **Input:** an on-screen keyboard for text fields.
- **Online:** any online play.

## 3. What is missing for a professional, published game

### 3.1 Engine features

| Need | Why it matters | As a module |
|---|---|---|
| Spatial structures and streaming | Very large worlds | A `visibility` interface, with `asset_source` streaming below |
| Localization | Stores expect several languages; Play and the App Store list them | `localization`: `po` (gettext's files), `null` (ADR 0098) |
| Accessibility | Platform reviews and players ask for it: text size, colour-blind modes, subtitles (remapping exists, ADR 0074) | Settings over existing modules |
| Settings menu and display modes | Resolution, fullscreen and borderless, frame cap, quality presets | A `settings` service in the runtime spine, with values from each module |
| Save system | Versioned saves, migration, corruption safety, cloud sync hook | `save_storage`: `local_files`, `null`; the stores' clouds through `cloud_saves` (ADR 0097) |
| Asset streaming | Big games can't load everything at start | `asset_source`: `bundles` and `files` exist (ADR 0047); still missing: loading a bundle on a thread of its own, and bundles downloaded on demand |

Already done in Phase 12, and no longer missing: PBR materials with normal, occlusion and emissive
maps, tangents from `tangent_generator` (ADR 0033); transparent, cut-out and double-sided materials
(ADR 0034); frustum culling (ADR 0031); instancing and levels of detail from `mesh_simplifier`
(ADR 0032); gamepads through `input_device` (ADR 0035); skeletal animation through `animation`:
`ozz`, `null`, with GPU skinning (ADR 0036); point and spot lights in `forward` and
`forward_plus` (ADR 0037); particles through `particles`: `cpu`, `gpu`, `null` (ADR 0038, 0066, 0067);
2D sprites, sprite-sheet animation and tile maps with collisions, drawn by `forward` (ADR 0039),
with parallax, 9-slice sprites, sorting by height and animated tiles (ADR 0049), and maps from
Tiled through `tile_map_format`: `tiled`, `null` (ADR 0050); environment lighting from HDR images
and bloom (ADR 0040); blending between shadow cascades, a frame limit on battery and almost no
heap allocations per frame (ADR 0041); levels of detail made at build time (ADR 0042); atlases
packed at build time (ADR 0052); shadows from point and spot lights (ADR 0059 to 0063); compute
shaders on every graphics API (ADR 0064); root motion, animation events, crowds and clips built at
build time (ADR 0068 to 0072); menus driven by a gamepad (ADR 0073); actions rebound by players
(ADR 0074); and a cursor aimed with a stick (ADR 0075).

### 3.2 Tools

| Need | Today | Missing |
|---|---|---|
| Project setup | An installable SDK of the engine's sources, `find_package(DreamEngine)`, `dream new` with a template, games in their own repositories (ADR 0045) | A binary SDK if first builds get too slow; `dream` commands to add modules and update a game's `vcpkg.json` |
| Editor | Editor v1 (ADR 0046): a scene view, an entity tree, an inspector built from components' field descriptions, saving to TOML with undo, and Play through hot reload, with its panels as `editor_panel` modules | An asset browser, handles to move entities in the view, editing 2D scenes, multi-selection and copying, field descriptions for the remaining components |
| Asset pipeline | glTF with levels of detail made at build time; PNG to KTX2 by a texture cooker chosen per platform; Slang; an asset database of what each asset needs, which fails the build for a missing one, and bundles shipped apart (ADR 0047) | Importers for FBX and audio, Play Asset Delivery packs on Android, an asset browser in the editor |
| Release pipeline | Versions from tags; release builds with symbols kept apart and sent to Sentry and Google Play; `<game>_release` and `<game>_aab`; release workflows for the engine's SDK and, through `dream new`, for each game (ADR 0048). Test CI is paused | Signed artifacts, store uploads, a Linux SDK, and optional installers (below) |

### 3.3 Store requirements

**Steam (Windows, and later Linux and macOS)**
- Steamworks integration: achievements, cloud saves, the overlay, rich presence, Steam Input and
  DRM if wanted. **The Steamworks SDK is not permissively licensed**, so under
  [ADR 0022](adr/0022-licenses-and-frozen-libraries.md) it can't be a dependency in this
  repository. A game implements it as a **module of its own**, such as `achievements: steam`, over
  the engine's interfaces ([ADR 0083](adr/0083-proprietary-sdks-in-game-modules.md)), as consoles
  will be.
- Steam Deck Verified expects:
  - full gamepad support: gamepads drive actions (ADR 0035), menus (ADR 0073), rebinding
    (ADR 0074) and games aimed with the pointer (ADR 0075);
  - legible text at 1280×800;
  - an on-screen keyboard for text input;
  - running on Linux natively or under Proton.

  That makes Linux testing part of the Steam work.
- Display options (fullscreen, borderless, resolution, V-sync) and a settings menu.
- Release builds with symbols kept for crash analysis.

**Google Play**
- **Android App Bundle (AAB)** instead of APK, and a real release key with Play App Signing. The
  template signs release builds with the debug key today.
- Raise `targetSdk` each year to the level Play requires. The template targets 35.
- Version codes from the build, 64-bit only (already the case), and 16 KB memory page support for
  newer devices (check the NDK and libraries).
- Play Billing for in-app purchases, and Play Games Services for achievements and saved games.
  These are proprietary SDKs, so they are game modules too (ADR 0083).
- The Data safety form and a privacy policy. A consent dialog (UMP) if there are ads or analytics.
- Adaptive icons, store screenshots, and the release-build crash and vitals data Play shows.

**App Store (iOS and iPadOS) and Mac App Store**
- Code signing, provisioning profiles, App Store Connect, TestFlight.
- StoreKit for purchases, Game Center for achievements and leaderboards, iCloud for saves. These
  are system frameworks, so the restriction is Apple's terms, not the license policy.
- A privacy manifest, app icons and launch screens, ProMotion frame pacing, and safe areas (the
  engine already reports these).
- On the Mac outside the store: notarization. Macs with Apple silicon only, without universal
  binaries for Intel Macs (ADR 0087).

**Every store**
- Age ratings (IARC), store pages, a crash-report backend (uploads to Sentry or Backtrace exist,
  ADR 0043), analytics if wanted, terms and privacy documents, and a support contact.

## 4. The plan

The original roadmap ended with Phase 12 (feature backlog) and Phase 13 (new platforms). This plan
keeps Phase 12, and splits what follows into tools, Apple platforms, store readiness, online play,
and the remaining platforms. Each phase below lists what is done and what is missing, apart.

### At a glance

| Phase | State | Missing |
|---|---|---|
| 12. Features | In progress | Characters, as games need them; Mali phones, next; materials and environment; effects; hand-made levels of detail |
| 13. Tools | Main parts done | A binary SDK, `dream` commands for modules, more editor tools, more importers, Play Asset Delivery, bundles loaded on a thread |
| 14. Apple platforms | Main parts done; paused | Notarization and TestFlight, waiting on a paid Apple developer account; Apple builds in CI, waiting on test CI running again |
| 15. Store readiness, Windows, Android, macOS and iOS | Partly done ahead | Game modules, store interfaces and the first store modules in Toppler Valley on Steam, Google Play and the App Store, saves with iCloud, settings and display modes, localization, accessibility, an on-screen keyboard, consent, tracking permission and analytics, release signing, Steam depots, App Store uploads and notarization, Linux |
| 16. Online play | Not started | Everything |
| 17. More platforms | Not started | Everything |

### Phase 12: features (in progress)

Phase 12 adds the features games most often need, each as a module or a renderer setting, checked
on the five PC graphics backends and on phones. Each one that can be seen has a sample of its own,
whose picture is compared on every backend ([samples/README.md](../samples/README.md)). Before a
rendering feature is called done, its pictures are also checked on an Adreno, a Mali and an Xclipse
phone, with Vulkan and OpenGL ES. Every sample was last checked that way on 2026-12-07, on the
Galaxy A52s's Adreno 642L, the Redmi Note 10S's Mali-G76 and the Galaxy A57's Xclipse 550; they
draw the same, after filtered shadows on every Vulkan GPU (ADR 0081) and buffer writes that Mali
GPUs with OpenGL ES no longer fail (ADR 0082).

**Done**

| Area | What works now | Design | Guide | Sample |
|---|---|---|---|---|
| Rendering base | The OpenGL backends; render targets; HDR with PBR Neutral tone mapping; the renderer as a module | ADR 0026, 0027, 0028, 0030 | | `render_targets`, `render_demo` |
| Shadows | Cascaded shadows from the sun, which give way from one cascade to the next by a fine dither, with fewer samples on phones | ADR 0029, 0041, 0077 | | `shadows` |
| Performance | Frustum culling; instancing; levels of detail, made at build time; almost no heap allocations per frame; a frame limit on battery | ADR 0031, 0032, 0041, 0042 | | `forest` |
| Materials | Metallic-roughness PBR with normal, occlusion and emissive maps; transparent, cut-out and double-sided surfaces | ADR 0033, 0034 | [Materials](guides/materials.md) | `materials` |
| Lights | Point and spot lights: 16 with `forward`, 256 with `forward_plus`; shadows from spot and point lights, kept while nothing they see changes, read with fewer samples on phones; lit shaders without lights' shadows for frames with none in view | ADR 0037, 0059, 0060, 0061, 0062, 0063 | [Lighting](guides/lighting.md) | `lights` |
| Environment | Lighting and reflections from HDR images, drawn as the sky; bloom | ADR 0040 | [Environment](guides/environment.md) | `environment` |
| Effects | Particles on the CPU: fire, smoke, sparks, one-off bursts; color, opacity, size and speed following curves over their life; flipbook textures; effect files shared between scenes, reloaded while the game runs; trails behind particles and moving entities; soft particles that fade before surfaces. A `gpu` module, listed first by default, moving tens of thousands and their trails with compute shaders, falling back to `cpu` where the device can't | ADR 0038, 0054, 0055, 0056, 0057, 0058, 0066, 0067 | [Particles](guides/particles.md) | `particles`, `gpu_particles` |
| 2D | Sprites, sprite-sheet animation, tile maps with collisions, pixel art kept crisp; parallax backgrounds that repeat, 9-slice sprites, sorting by height for top-down games, animated tiles; levels from the Tiled map editor; atlases packed at build time; a renderer for 2D alone | ADR 0039, 0049, 0050, 0052, 0053 | [2D games](guides/sprites.md) | `platformer`, `top_down` |
| Compute | Compute shaders and storage buffers on all six graphics APIs, the barriers placed by the engine | ADR 0064 | [Compute](guides/compute.md) | `compute` |
| Characters | Skeletal animation with fades between clips, skinned on the GPU; root motion carrying characters on with their feet planted; animation events, such as footsteps, from a file beside the model; joints sent once a frame, with characters sharing a mesh drawn together, for crowds; clips built at build time | ADR 0036, 0068, 0069, 0071, 0072 | [Animation](guides/animation.md) | `animation`, `characters` |
| Input | Gamepads, with analog sticks and triggers bound to actions; menus stepped through with a gamepad's d-pad and buttons; actions rebound by players while the game runs, and kept; an on-screen cursor that a stick aims, for games aimed with the pointer; tried with an Xbox 360 controller on the PC and a PS4 controller on a phone | ADR 0035, 0073, 0074, 0075 | [Input](guides/input.md) | `input`, `ui`, `toppler` |

**Missing, in the order planned**

The order puts first what stops a game from being made or shipped. Characters that move, and
gamepads for menus and aiming, are done; next come frame rates on Mali phones, whose GPU was the
slow part in every measurement of this phase. The rest of character work waits for a game that
needs it.

| # | Area | What is missing | Builds on |
|---|---|---|---|
| 1 | Characters | Inverse kinematics, blend trees and morph targets, as games need them | ADR 0036, 0068, 0069, 0071, 0072 |
| 2 | Mali phones | `gpu` particles on Mali GPUs with OpenGL ES, whose trails still read their points in the vertex shader; the particles are read as instances (ADR 0066, 0079, 0080). Timings with OpenGL ES on Mali GPUs from before ADR 0082, which made the lights sample about five times faster there, are to be measured again. Sorting lights on the GPU is set aside: on the CPU it costs a phone 0.3 to 1.2 ms with 245 lights, and the slower phone's GPU is its slow part (ADR 0065) | ADR 0037, 0059, 0060, 0061, 0062, 0063, 0065, 0066, 0076, 0077, 0078, 0079, 0080, 0082 |
| 3 | Materials and environment | Reflection probes for interiors, reading `.gltf` files so Blender's images are cooked, environments prepared at build time, order-independent transparency, antialiased cut-outs | ADR 0033, 0034, 0040 |
| 4 | Effects | Sorted blended particles in the `gpu` module, and soft particles cheap enough for Mali phones | ADR 0038, 0058, 0066, 0067 |
| 5 | Levels of detail | Hand-made versions, such as glTF's `MSFT_lod`, taking priority over made ones | ADR 0032, 0042 |

Not yet given a place in any phase, though sections 2 and 3 name them: ragdolls, lit sprites, visual
effects beyond particles, and very large worlds, with spatial structures and streaming.

### Phase 13: tools for making games

**Done**

- **Installable SDK** (ADR 0045): the SDK is the engine's sources, installed with
  `cmake --install`; `find_package(DreamEngine)`; `dream new <name>` with a project template; and
  games in their own repositories.
- **Editor v1** (ADR 0046): `dream_editor`, a program built on the engine with its interface in
  Dear ImGui. It has:
  - a scene view, from a camera of its own, where a click selects;
  - an entity tree and an inspector, with components describing their fields through a reflection
    registry, and a game's own components edited by their values' types;
  - saving scenes to TOML, keeping their order, with undo;
  - Play, which builds and starts the game, and sends it each save through hot reload.

  Panels are `editor_panel` modules over `debug_ui`, so a project can add its own.
- **Asset database** (ADR 0047): the build records every asset, what it needs, its bundle, and the
  platform and cooker it was built for, and fails for a file that names a missing one; bundles
  ship apart, on PC in archives of their own, read through the `asset_source` interface's `bundles`
  module while mounted.
- **Release pipeline** (ADR 0048):
  - versions from tags: the engine's from `engine-v<version>`, checked against `CMakeLists.txt`;
    each game's from `v<version>`, in the game, its log, its crash reports, its Windows file
    properties and its Android `versionName` and `versionCode`;
  - release builds that keep their symbols apart from what ships, archived with each release,
    uploaded to Sentry when a game sets it up, and in the Android bundle for Google Play;
  - `<game>_release`, the package or APK and bundle with a symbols archive, and `<game>_aab`;
  - the engine's release workflow, which publishes the SDK, and a release workflow in each game
    from `dream new`, on a self-hosted runner.

**Missing**

| Area | What is missing |
|---|---|
| SDK | A binary SDK, if first builds get too slow; `dream` commands that add modules or update a game's `vcpkg.json`; a Linux SDK |
| Editor | An asset browser, handles to move entities in the view, editing 2D scenes from a 2D camera, multi-selection and copying, and field descriptions for the remaining components |
| Assets | Importers for FBX and audio, Play Asset Delivery packs on Android, loading bundles on a thread of their own, and bundles downloaded on demand |

Optional, for the future, when a store or a direct download needs one: **installers.** None are
made now, since Steam installs from depots, GOG makes its own, and a zip suits itch.io. The
options, with their licenses:

| Tool | License | Fits |
|---|---|---|
| NSIS | zlib, permissive | A plain `.exe` installer for direct downloads; no conditions at all |
| Inno Setup | Permissive, zlib-style; since 6.5.0 its makers ask commercial users to buy a license, without requiring it | The same, with a friendlier scripting language |
| WiX Toolset | Source under MS-RL; using its releases to make money needs its Open Source Maintenance Fee above US$10,000 a year in revenue | MSI packages, which some stores and companies want |
| MSIX | Microsoft's format | The Microsoft Store; needs a code-signing certificate |

Each would be a `<game>_installer` target, from the release's package, like `<game>_release`.

### Phase 14: Apple platforms, macOS and iOS

**Done**

| Area | What works now | Design |
|---|---|---|
| macOS on MoltenVK | `macos-debug` and `macos-release` presets for Apple silicon, in the engine and the game template; windows that draw into a Metal layer; the `vulkan` module on MoltenVK; a `[modules.macos]` table in every configuration, without OpenGL; the crash handler, process statistics and heap counting on Apple platforms; all tests pass, and every sample's picture matches its reference on an M1 Pro | ADR 0084 |
| Mac `.app` packages | `<game>_package` makes a signed `.app` carrying the Vulkan loader and MoltenVK, so players need no Vulkan SDK; `<game>_release` zips it, with its `.dSYM` apart | ADR 0085 |
| Mac icons and textures | `dream_add_game`'s `ICON` becomes the `.app`'s icon; cooked textures load as ASTC 4x4 on Apple silicon | ADR 0086 |
| Apple silicon only | Macs with Apple silicon are the ones supported: no universal binaries for Intel Macs, and packages carry arm64 code alone | ADR 0087 |
| iOS on MoltenVK | `ios-arm64` and `ios-simulator` presets for iOS 16.3, in the engine and the game template; MoltenVK linked into the program; a `[modules.ios]` table in every configuration; `.app` and `.ipa` packages with icons, signed from settings outside the repository; Toppler plays in the Simulator, with touch and safe areas, and resumes after going to the background, and runs on an iPhone 11 | ADR 0088 |
| iOS on a device | An `orientation` setting in `[app]`, for iOS and Android; pausing, resuming and losing the surface checked on an iPhone 11; menus dimming past the safe area | ADR 0089 |
| Metal on the Mac | A `metal` graphics module, with shaders compiled by Slang to the Metal Shading Language, compute shaders and storage buffers; a `_metal_check` for every sample, each matching its reference picture on an M1 Pro under Metal's validation | ADR 0090 |
| Metal first | `metal` listed before `vulkan` in every Mac and iPhone table, MoltenVK packaged only for games that list `vulkan`; shaders compiled into Metal libraries at build time, a first start three times faster; Toppler on Metal on an iPhone 11 and in the Simulator; Metal using about a quarter less CPU than MoltenVK, for the same GPU time | ADR 0091 |
| Apple releases | `<game>_release` on Macs and iPhones keeps symbols apart, as on Windows and Android: the `.app` zipped, or the `.ipa`, with the program stripped, and its `.dSYM` in a symbols zip beside it | ADR 0085, 0088 |
| Apple GPUs in the checks | Every sample's Metal and MoltenVK checks run on an iPhone 11 with `tools/iphone_checks.py`, at full resolution and in landscape, each sample's two pictures matching; a `_metal_check` for the render targets sample; start times logged with the first frame, Metal's 20 to 110 ms in the feature samples against MoltenVK's 20 to 210 ms | ADR 0092 |

**Done ahead of the phase**

What the rest of the phase builds on, written for Windows and Android:

| Area | What works now | Design |
|---|---|---|
| Platform | `sdl3` supports macOS and iOS: windows, input, touch and gamepads | ADR 0035 |
| Audio | `miniaudio` speaks CoreAudio on both | |
| Phone lifecycle | Pausing, resuming, losing and getting back the surface, and low-memory warnings, written for Android | |
| Safe areas | Reported to games, as iPhones' notches and rounded corners need | |
| Shaders | Slang, which compiles to Metal as well as SPIR-V, and the `vulkan` module, which MoltenVK can run | |
| Testing | Screenshot checks against reference images, and scripted runs on the `null` backends | |

**Missing, in the order planned**

The order gets games running on Apple hardware first, through MoltenVK, and writes the native
`metal` backend once builds, packages and devices are in hand to check it on.

What is left waits on things outside the code, so the phase is paused here and Phase 15's first
step, which needs neither, comes before it:

| # | Step | What is missing | Waits on |
|---|---|---|---|
| 1 | Notarization | Mac builds signed with a Developer ID certificate and notarized, which macOS needs to open a game downloaded outside the store | A paid Apple Developer Program account, which there isn't yet: the free personal team signs builds for one's own iPhone, but issues no Developer ID certificate and can't notarize |
| 2 | TestFlight | `.ipa` files signed for distribution and uploaded to App Store Connect, for testers; the same uploads serve App Review in Phase 15's store build artifacts | The same paid account, and an app record in App Store Connect |
| 3 | Apple builds in CI | The engine's checks built and run on GitHub's macOS runners, the iPhone checks in the Simulator, whose GPU is the Mac's; and Mac and iPhone releases in the game template's release workflow, which builds Windows and Android on a self-hosted Windows runner and would need a Mac runner | Test CI running again: it is kept off for now, started only by hand (`workflow_dispatch` in `.github/workflows/ci.yml`), and an Apple job would be no different until it runs on every push. iPhone checks on a device stay by hand, over USB, as Android's do (ADR 0092) |

Store services wait for Phase 15, which makes game modules and the store interfaces, and writes
Game Center, StoreKit and iCloud modules over them on both Apple platforms.

**Pass condition:** Toppler and the render demo match their screenshot references on a Mac and an
iPhone, and Toppler goes through TestFlight.

### Phase 15: store readiness, Windows, Android, macOS and iOS

**Done ahead of the phase**

- **Crash uploads:** `crash_upload` with `sentry`, `backtrace` and `null` (ADR 0043).
- **Input remapping** by players, kept between runs (ADR 0074); the `ui` sample's settings screen
  is a start for a settings menu template.
- **Android App Bundles**, built by `<game>_aab` (ADR 0048).
- **Game module folders** (ADR 0093): `dream_add_game`'s `MODULE_DIRS`, found before the engine's
  `modules`, and Android libraries, resources and manifest elements declared by modules, checked by
  the engine's `dream_hello_game_module` and by a module in Toppler Valley on Windows and Android.
- **Achievements and billing** (ADR 0094): the first two store interfaces, with `null` and `local`
  backends, the runtime's `Achievements` and `Billing`, and the `stores` sample; Toppler Valley
  uses the `local` backends.
- **Leaderboards and cloud saves** (ADR 0095): the next two, with conflicts between devices'
  saves for the game to resolve; the `stores` sample uses them too.
- **Presence and ads** (ADR 0096): the last two store interfaces; ads stay unpersonalized until
  the game says the player consented.
- **Saves** (ADR 0097): `save_storage` with `local_files`, two copies of each slot with checksums,
  and `null`; the runtime's `Saves`, which upgrades old save formats step by step and copies saves
  to `cloud_saves`; and the `saves` sample.
- **Localization** (ADR 0098): `localization` with `po`, gettext's files, and `null`; the
  runtime's `Localization`, which starts in the system's language, falls back to the default
  language's text, fills in placeholders and chooses plural forms; and the `localization` sample
  in English, Spanish and Polish.
- **Display modes** (ADR 0099): windowed, borderless and exclusive full screen with the screen's
  resolutions, as optional platform capabilities `sdl3` has on desktops; `set_vsync` on Vulkan,
  Direct3D 11 and 12, and OpenGL; the runtime's `Display`, which applies the player's choice at
  once and keeps it in `user:/settings/display.toml`; and the `display` sample.
- **Translated UI documents** (ADR 0100): elements marked `data-text="key"` show their key's
  text, translated again in place when the language changes, with the language's font loaded;
  the `ui` sample in English and Spanish.
- **A settings menu template** (ADR 0101): the runtime's `SettingsMenu` over a document the engine
  ships, with display mode, resolution, vsync, volumes and language, kept between runs; the
  `settings_menu` sample.
- **Text size and subtitles** (ADR 0102): `UserInterface::set_text_scale`, which grows text sized
  in em; documents that scroll what doesn't fit, by wheel, finger or focus; the runtime's
  `Subtitles`; their rows in the settings menu; and the `accessibility` sample.

From Phase 14, before this one starts: macOS and iOS builds, the `.app` and `.ipa` packages,
signing and provisioning from settings outside the repository, and TestFlight builds. Safe areas
are already reported to games.

**Missing, in the order planned**

Store SDKs are proprietary, so they live in games, never in the engine
([ADR 0083](adr/0083-proprietary-sdks-in-game-modules.md)): the engine gives the interfaces, their
`null` and `local` backends, and the means for a game to add modules of its own. Toppler Valley, a
game in a private repository of its own, made with `dream new`, is where the store modules are
written and checked, on Steam, Google Play, the App Store and the Mac App Store. Apple's store
services are system frameworks, so only Apple's terms limit them, not the license policy; they are
still game modules, as the other stores' are, so every store's modules live in one place.

| # | Step | What is missing |
|---|---|---|
| 1 | Game modules on Apple platforms | The frameworks a game module links, its Info.plist keys, entitlements and Objective-C or Swift code, checked with Toppler Valley on a Mac and an iPhone when Phase 14 resumes. Windows and Android are done (ADR 0093) |
| 2 | First store modules | In Toppler Valley: Steam achievements on Windows; Play Games achievements and Play Billing on Android; Game Center achievements and leaderboards and StoreKit purchases on iOS and macOS, checked in App Store Connect's sandbox. Steam Cloud and Play Games saved games as `cloud_saves` modules, and iCloud on iOS and macOS. They need the developer accounts, the stores' test products and, for Steam and Play, the SDKs downloaded there |
| 3 | Player-facing basics | The Mac's own full screen and vsync on Metal; text running right to left; color-blind modes; an on-screen keyboard for text fields, the system's on phones and tablets; and frame pacing on ProMotion displays |
| 4 | Consent and analytics | A `consent` interface (`null`, and `ump` and App Tracking Transparency as game modules) and `analytics` (`null`, `local_log`, an open backend such as PostHog through HTTP); a player-facing consent setting for crash uploads, and uploads from Linux, macOS and iOS; a privacy manifest per game, listing what its modules collect |
| 5 | Store build artifacts | Release signing from a keystore outside the repository, Play App Signing, target SDK updates, Play feature checks, Steam depots, and code signing for Windows, which SmartScreen warns about without; uploads to App Store Connect for TestFlight and review, Mac App Store packages, and notarized Mac builds for Steam and direct downloads |
| 6 | Linux | Made a tested platform, for Steam Deck |

**Pass condition:** Toppler Valley, with its store modules, passes Steam Deck Verified checks, the
Google Play pre-launch report, and App Review for iOS and the Mac App Store.

### Phase 16: online play

Not started: everything below is missing.

Online play splits into four interfaces, so a game takes only what it needs and each part can be
replaced.

| Interface | Job | Backends |
|---|---|---|
| `net_transport` | Moving packets: reliable and unreliable channels, connections | `enet` (MIT), `gns` (Valve's GameNetworkingSockets, BSD-3), `websocket` for browsers and restrictive networks, `loopback` for tests, `null`; as game modules: `steam_networking` |
| `net_replication` | Keeping the world in sync | `snapshot` (server-authoritative state with interpolation and client prediction), `rollback` (deterministic inputs, for fighting and action games), `null` |
| `online_services` | Accounts, friends, presence, lobbies, matchmaking, leaderboards | `nakama` (Apache 2.0, self-hostable), `local` for tests, `null`; as game modules: `steam`, `epic`, `google_play`, `game_center` |
| `voice_chat` (later) | Voice between players | `opus` (BSD), `null` |

**Steps:**
1. `net_transport` with `enet` and `loopback`. A two-player version of the arcade sample, over a LAN.
2. `net_replication: snapshot`: entities and components marked for replication, prediction and
   reconciliation, and lag and loss simulation in the transport for testing.
3. **Dedicated servers:** a headless build is already possible with the `null` platform, graphics
   and audio modules. Add a server preset, a Linux server container, and documentation for
   hosting.
4. `online_services: nakama`: sign-in, lobbies and matchmaking, and a relay for players behind
   NAT.
5. `net_replication: rollback` for games that need it, and `steam_networking` as a game module
   (ADR 0083).
6. **Security:**
   - encrypted transport, with libsodium (ISC) where the transport has none;
   - server authority, so the client is never trusted;
   - rate limits and basic cheat detection.

**Pass condition:** two phones and a PC play the same match through a dedicated server, at 150 ms
of simulated latency and 5% packet loss, and the match stays in sync.

### Phase 17: more platforms

Not started: everything below is missing.

- **Consoles** (Xbox, PlayStation, Switch): game modules (ADR 0083), in private folders under each
  vendor's developer agreement: platform, graphics API, store services. The interfaces built
  earlier are the points they plug into.
- **Web:** Emscripten, with `rhi: webgpu` and `net_transport: websocket`, as an option for demos.
- **Android TV, Chromebooks and foldables,** once resizable windows are in; gamepads and menus
  driven by them are (ADR 0035, 0073).

## 5. Decisions to make before these phases

1. **Proprietary store SDKs:** decided: they live only in games
   ([ADR 0083](adr/0083-proprietary-sdks-in-game-modules.md)). The engine defines the interfaces,
   one per kind of service (`achievements`, `leaderboards`, `billing`, `cloud_saves`, `presence`,
   `ads`), with `null` and `local` backends, and lets a game add module folders of its own; a game,
   or a studio's private repository of modules that its games share, implements Steam, Google Play,
   Apple and console backends there. The engine stays fully open source, with no exception to
   ADR 0022, and no second repository has to follow it. Rejected: the engine's own store modules,
   in a private repository beside it or in an optional folder of it.
2. **Editor technology:** decided: an editor hosted in the engine, with its interface in Dear
   ImGui, as the debug UI is. It is quicker to build, draws with the renderer games use, and its
   panels are `editor_panel` modules over `debug_ui`.
3. **Scripting:** decided: none. Games are written in C++, and hot reload covers assets. A
   `scripting` interface can still be added later as a module if a project needs one.
4. **The renderer as a module:** decided and done ([ADR 0030](adr/0030-renderer-module.md)).
5. **Order after Phase 12:** decided: tools (Phase 13), then Apple platforms (Phase 14), then
   stores (Phase 15), then online play (Phase 16), then the remaining platforms (Phase 17).

## 6. Summary

The engine can already ship small, polished 3D and 2D games on Windows and Android phones, built
from modules that swap through configuration, and with the testing, profiling and crash tooling,
crash uploads included, that professional work needs. Before a commercial release on Steam,
Google Play or the App Store, it most needs:
- macOS and iOS themselves (Phase 14);
- reflection probes (Phase 12), and an on-screen keyboard for text fields (Phase 15);
- a settings menu, localization and store services, Apple's included (Phase 15);
- release signing on Android, depots on Steam and App Store uploads; the App Bundle exists
  (Phase 15);
- an editor beyond scene editing: an asset browser and handles in the view (Phase 13).

Each of those is planned as a module, as is everything for online play, macOS and iOS, so a
project only carries what it uses.
