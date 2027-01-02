# DreamEngine: where it stands, and where it goes next

This document has three parts:
- how a game is made with the engine today, and what kind of game that can be;
- what is missing before a game can be published professionally on Steam, Google Play, the App
  Store and similar stores;
- the plan to close those gaps, including macOS, iOS and online play.

It reflects the repository on 2027-01-01. The plan is a proposal: each phase gets its own decisions
and ADRs when it starts.

## 1. The rule every plan follows: everything is a module

DreamEngine is built so that any capability can be swapped by editing a project's `dream.toml`.
Every feature is an **interface** in `interfaces/`, with one or more **backends** in `modules/`,
always including a `null` backend, which CI checks (`tools/check_layers.py`). The build compiles
only the backends a project lists, and the first one that starts at run time is used
([ADR 0006](adr/0006-module-system.md)).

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

### The second rule: art is made by people

Models, textures, images, icons, animations, fonts, music, sounds and other art, in the engine and
in every game made with it, are provided by a person and never made by AI, not even as a stand-in.
A step that needs art waits for it, and says what it needs. Text that players read may be written by
AI as a placeholder that starts with `[PH]`, until a person replaces it
([ADR 0137](adr/0137-human-made-art.md)).

| Art still to be made by a person | Made until now by |
|---|---|
| The game template's crate and ground, which every new game starts with | A script, `tools/make_sample_models.py` |
| The samples' models, textures, sprites, sounds, sky and particle images | Scripts, `tools/make_*.py` |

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
       ICON icon.png                 # One square PNG; without it, the engine's icon.
   )
   ```

   This builds a Windows executable, or on Android a native library and a `<name>_apk` target. It
   compiles the game's Slang shaders for every graphics backend it lists, cooks its textures,
   compiles its stories (ADR 0196), stages its assets, makes its icon for each platform (ADR 0138), and on PC adds a `<name>_package`
   target that writes `assets.pak`.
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
| Platforms | Windows, Android phones (arm64, Android 10 and up), Macs with Apple silicon, and iPhones (iOS 16.3 and up), tried on an iPhone 11. On Linux, what needs no window is tested in CI, under sanitizers; a game with a window builds but is untested. |
| Graphics | Six graphics APIs: Vulkan, Direct3D 11 and 12, OpenGL, OpenGL ES and Metal; the same picture on each. glTF models, static or skinned and animated (with animation graphs, root motion, animation events, crowds drawn together and clips built at build time), with metallic-roughness PBR materials, normal, occlusion and emissive maps, opaque, cut-out, blended and double-sided surfaces, and games' own shaders for their materials, which can share the scene's wind; one directional light with soft cascaded shadows, and point and spot lights, up to 256 with `forward_plus`; on PC, with `forward_hd`, ambient occlusion, temporal anti-aliasing, light that shows in fog, decals, spot lights that shine through pictures, color grading, and upscaling for slower cards, which adds up frames or is FSR 1; lighting from an HDR environment, which shiny surfaces reflect; fog, over what is far or lying low; HDR with PBR Neutral tone mapping and bloom; frustum culling, instancing and levels of detail, made at build time; particles; 2D sprites, sprite-sheet animation and tile maps, with crisp pixel art, parallax backgrounds, 9-slice sprites, sorting by height for top-down games, animated tiles, levels from the Tiled map editor, and atlases packed at build time; debug lines; compute shaders and storage buffers. |
| Textures | PNG files, and the images inside Blender's `.glb` exports, cooked at build time by a cooker chosen per platform: KTX2 with UASTC, or the smaller ETC1S, sent to the GPU as BC7 on PC and ASTC on phones; or kept as they are, as for pixel art. |
| Physics | 3D (Jolt or the engine's own impulse solver): bodies, joints, triggers, ray casts; with Jolt, levels from models, layers, and characters that walk, climb stairs, crouch and ride lifts. 2D (Box2D or Chipmunk). |
| Audio | WAV, MP3 and FLAC; streamed music; buses with volumes; sounds placed in 3D; groups, muffling and echo; rooms and doors; music in layers. |
| Interface | Menus and HUDs written in RML and RCSS (RmlUi or the engine's own `markup`), stepped through with a gamepad or the arrow keys with RmlUi, which also draws box shadows; Dear ImGui for debug tools. |
| Input | Keyboard, mouse, touch and gamepads, bound to named actions in the config, with analog values for sticks and triggers; menus driven by a gamepad; actions rebound by players in a controls screen, and kept; gamepads that rumble and phones that vibrate; a mouse that turns the camera. |
| Cameras | One that follows a character, over the shoulder or turning around it, out of the walls, aiming or locked on to an enemy. |
| Fights | Weapons held in a hand that hit the parts of others they pass through, however fast, and stop at walls. |
| Players' settings | Text in several languages, also those written right to left; a settings menu with display modes, graphics quality, volumes and language; text size, subtitles and filters for color-blind players; on-screen keyboards for text fields; the player's consent, asked before analytics, crash reports or personalized ads are sent. |
| Data | Scenes as TOML; levels from the Tiled map editor; saves with checksums, upgraded from old formats, and settings, in the user folder. |
| Networking | Players on one local network or a dedicated server: connections over UDP through ENet, messages that must arrive and messages better lost than late, hosts found without typing an address, and a simulated worse network to test with; worlds kept in sync, with interpolation and prediction; servers in a Linux container; every message encrypted, and a server's identity checked. |
| Workflow | Hot reload of shaders, models and textures; profiling; memory budgets; crash reports with stack traces and minidumps, uploaded to Sentry or Backtrace from Windows and Android; analytics, once the player agrees; screenshot tests. |
| Power | A frame limit, and a lower one on battery, which also asks a phone's display to slow to match. |
| Shipping | Release builds with their symbols kept apart: a PC folder with the executable and `assets.pak`, which runs wherever it is put, whatever the folder is called (ADR 0189), and an Android APK and App Bundle, signed with the game's upload key for Google Play (ADR 0136); each with the game's icon, made from one image (ADR 0138). |

Good fits today: puzzle and physics games, arcade and casual mobile games, 2D platformers and
pixel-art games, top-down 2D games, small 3D scenes with props and animated characters, games
played with a gamepad, games for players on one local network, prototypes and game jams.

Not yet possible without writing engine code first:
- **Characters:** cloth that folds, such as flags and wide capes, and mouths that follow a voice by
  themselves (skeletal animation with fades between clips, animation graphs that blend them, root
  motion, animation events, crowds, clips built at build time, feet that fit the ground, heads that
  look at things, ragdolls, expressions, and hair and coats that swing exist).
- **Rendering:** light in rooms that changes as the game runs (it is baked beforehand),
  water that flows, visual effects beyond particles, very large open worlds (culling, instancing and LODs exist, and
  levels that load in areas and textures by level of detail, but no spatial structures).
- **2D:** lit sprites (sprites, sprite sheets, atlases, tile maps with collisions, parallax,
  9-slice sprites, animated tiles and Tiled maps exist).
- **Online:** a copy of the services running with a cloud provider, Steam networking, physics in rollback, and servers that send each player only what they may see
  (matches on one local network and over the internet, over IPv4 and IPv6, through dedicated
  servers or relays in several regions, kept in sync or rolled back, encrypted, with matchmaking,
  friends, lobbies and bans, players who drop coming back to the same match, players matched only
  with their own game version, limits on new connections, files and a guide for hosting the
  services with HTTPS, secrets, backups and health checks, and ranked play: results that servers
  report, skill ratings that matchmaking pairs by, history, leaderboards and rematches, played in
  `arcade_duo`'s ranked mode, exist).

## 3. What is missing for a professional, published game

### 3.1 Engine features

| Need | Why it matters | As a module |
|---|---|---|
| Spatial structures | Very large open worlds (areas that load around the player, and rooms left out while out of sight, exist: ADR 0171, 0172) | Other modules of `visibility` |
| Saves in the stores' clouds | Players change devices (saves with checksums and upgrades exist, ADR 0097) | `cloud_saves` modules, in games (ADR 0095) |
| Online play beyond the local network | Most multiplayer games are played over the internet (local matches, kept in sync, dedicated servers, encrypted traffic, matchmaking onto servers, rollback, server authority with cheat checks, names, friends, lobbies and bans, a relay for players who host behind NAT, IPv6, reconnecting to a running match, matches only between players of one game version, limits on new connections, relays in several regions, the files and guide for hosting the services, matches checked between Macs, iPhones, Android phones and PCs, ranked play, with results, ratings, history, leaderboards and a sample's ranked mode, lobbies and friends that change as they happen over Nakama's realtime socket, players who meet on the relay connected directly where their routers allow, and each player sent only what they may see, exist: ADRs 0114, 0115, 0117 to 0123, 0125 to 0135) | The services running with a cloud provider, played from phones on mobile data, which also checks direct connections between phones on different networks; physics in rollback; Steam networking (Phase 16, [#133](https://github.com/jarts301/DreamEngine/issues/133)) |
| Asset streaming | Big games can't load everything at start | `asset_source`: `bundles`, `files` and `null` exist (ADR 0047); assets, scenes and a level's areas load in the background, with their bundles (ADR 0170, 0171); `texture_streaming`: `mips` and `null` have models' textures only as sharp as the view needs (ADR 0195); still missing: bundles downloaded on demand |

What is already done is in [section 4](#4-the-plan), phase by phase, with the samples that show it.

### 3.2 Tools

| Need | Today | Missing |
|---|---|---|
| Project setup | An installable SDK of the engine's sources, `find_package(DreamEngine)`, `dream new` with a template, games in their own repositories (ADR 0045); `dream update`, which keeps a game's `vcpkg.json` and `find_package` in step with its SDK (ADR 0113) | A binary SDK if first builds get too slow; a `dream` command that adds modules |
| Editor | Editor v1 (ADR 0046): a scene view, an entity tree, an inspector built from components' field descriptions, saving to TOML with undo, and Play through hot reload, with its panels as `editor_panel` modules; handles with snapping, selecting several, copying, and prefabs (ADR 0175, 0176) | An asset browser, editing 2D scenes, field descriptions for the remaining components |
| Asset pipeline | glTF with levels of detail made at build time; PNG, and the images inside models, to KTX2 by a texture cooker chosen per platform; Slang; an asset database of what each asset needs, which fails the build for a missing one, and bundles shipped apart (ADR 0047) | Importers for FBX and audio, Play Asset Delivery packs on Android, an asset browser in the editor |
| Release pipeline | Versions from tags; release builds with symbols kept apart and sent to Sentry and Google Play; `<game>_release` and `<game>_aab`; release workflows for each game, through `dream new` (ADR 0048); an SDK beta on GitHub's Releases page from every merge, numbered by pull requests' release labels, and stable releases promoted from checked betas, which deletes the betas they replace (ADR 0110); Android releases signed with an upload key kept outside every repository (ADR 0136); tests on Windows and Android in CI for every pull request, and on a Mac by hand (ADR 0124); the samples' GPU checks built every night, which a beta must have passed to become stable (ADR 0153); pull requests' Windows build reusing what `main` compiled (ADR 0154); workflows that name each action by its commit, check what they download, and are checked themselves (ADR 0140); libraries and workflows' actions checked daily for published vulnerabilities, libraries for their licenses on every pull request (ADR 0141), and listed in every release (ADR 0145); tests under sanitizers on Linux for every pull request and on Windows every week, and fuzzers for the files and messages the engine reads, whose first long runs' finds, in settings, tile maps, textures and images, are corrected (ADR 0142) | Signed Windows artifacts, store uploads, macOS and Linux SDKs in releases, and optional installers (below) |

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
  - an on-screen keyboard for text input, which the engine has (ADR 0104);
  - running on Linux natively or under Proton.

  That makes Linux testing part of the Steam work.
- Display options (fullscreen, borderless, resolution, V-sync) and a settings menu, which exist
  (ADR 0099, 0101).
- Release builds with symbols kept for crash analysis.

**Google Play**
- **Android App Bundle (AAB)** instead of APK, signed with an upload key for Play App Signing, which
  exists (ADR 0136).
- Raise `targetSdk` each year to the level Play requires. The template targets 36, required since
  August 2026.
- Version codes from the build, 64-bit only, and 16 KB memory page support for newer devices, which
  the engine has; a prebuilt library that a game adds needs it too.
- Play Billing for in-app purchases, and Play Games Services for achievements and saved games.
  These are proprietary SDKs, so they are game modules too (ADR 0083).
- The Data safety form and a privacy policy. A consent dialog (UMP) if there are ads or analytics.
- An adaptive icon, which the build makes from the game's `ICON` (ADR 0138); store screenshots, the
  listing's own icon, and the release-build crash and vitals data Play shows.

**App Store (iOS and iPadOS) and Mac App Store**
- Code signing, provisioning profiles, App Store Connect, TestFlight.
- StoreKit for purchases, Game Center for achievements and leaderboards, iCloud for saves. These
  are system frameworks, so the restriction is Apple's terms, not the license policy.
- A privacy manifest and app icons, which exist (ADR 0109, 0088), launch screens, ProMotion frame
  pacing, and safe areas (the engine already reports these).
- On the Mac outside the store: notarization. Macs with Apple silicon only, without universal
  binaries for Intel Macs (ADR 0087).

**Every store**
- Age ratings (IARC), store pages, a crash-report backend (uploads to Sentry or Backtrace exist,
  ADR 0043), analytics if wanted, terms and privacy documents, and a support contact.

## 4. The plan

The original roadmap had Phases 0 to 13. This plan keeps them up to Phase 12, and splits what
follows into tools, Apple platforms, store readiness, online play, the remaining platforms, and
third-person games in rich 3D places.

### How each phase is written

Every phase has the same parts, in the same order:

- **State:** *Done*, *In progress*, *Paused* or *Not started*, with what comes next or what it
  waits on.
- **Goal:** what the phase is for.
- **Done:** one row for each area, with what works now, the decisions behind it
  ([ADRs](adr/README.md)) and its guide, and the samples that show it.
- **Missing:** one row for each step, in the order planned, with what it builds or waits on, and
  the GitHub issues that track it. The issues hold each step's details and its discussion; this
  document keeps the phases, their order and the reasons for it.
- **Notes:** only where a phase needs them.
- **Pass condition:** what has to be true to call the phase done.

The **Samples** column names the samples in [samples/](../samples/README.md) that show a feature
or run it in their checks, the best one to start from first. "All" means every sample does, and
"—" that no sample shows it, as with most tools. [Samples by phase](#samples-by-phase) lists them
the other way round, from each sample to its features. A change that adds a feature adds its row
here, and a new sample goes in both places.

### At a glance

**Last priority, done:** SDK releases from every merge into `main`, as betas and stable releases on
GitHub's Releases page ([the plan](release-plan.md), ADR [0110](adr/0110-sdk-releases-from-every-merge.md)).
`engine-v0.3.0` is the first stable release with an SDK. Only the plan's last step is left, with
Phases 14 and 15.

**Current priority:** third-person games in rich 3D places, for PC first
([Phase 18](#phase-18-third-person-games-in-rich-places)). Its first step is done: characters
that walk through a level, the cameras that follow them, blended animation and weapons that hit. Its
second is too, a renderer for PC graphics cards: `forward_hd` has ambient occlusion, temporal
anti-aliasing, light in fog, decals, pictures that lights shine through, color grading and
upscaling. So is its third, connected places: areas
load in the background around the player, rooms out of sight aren't drawn, places remember what
happened in them, there are things to use, and the editor has handles, copying and prefabs to fill
them. So is its fourth: enemies walk around walls, see, hear and decide; sound comes through doors and
echoes as the room does, and music follows the game; feet stand on stairs and slopes, heads look at
things, and bodies fall limp. Of its fifth, light and nature, skies that follow the sun, mist that
drifts, light for rooms, plants that cover the ground and water with waves are done, and so are mesh
shaders for detailed models and textures by level of detail. So is its sixth, telling a story:
conversations, cinematics, faces with expressions, and hair and coats that swing. Its seventh, what new
graphics cards can do, is nearly done: with Vulkan they find shadows, reflections and the light between
surfaces by tracing rays and show pictures made between frames, and on any card a smaller scene gets its
detail back from several frames. The same with Direct3D 12 is next, then camera and image effects. The
engine's 1.0 comes after the phase's ninth step, the PC and Mac releases.

**Online play (Phase 16)** waits on accounts. Steps 1 to 4, players on one local network, their
worlds kept in sync, dedicated servers, and online services that put players on a server through
Nakama, are done, and so are step 5's rollback, step 6, security: encrypted traffic, limits on what
players send, inputs checked by the host, and `anti_cheat`, which warns and disconnects cheaters,
step 7: names, friends, lobbies, verified players and bans, and a relay for players who host behind
NAT, step 11: players who drop, as phones do, come back to the same match, and step 12: players meet
only players of their own game version, and old versions are told to update. Step 13, running the
services for real players, is half done: the engine's part, limits on new connections, secrets kept
out of command lines and logs, health checks, relays in several regions and
`tools/online/production` with its guide. Its other half, a copy with a cloud provider played from
phones on mobile data, needs an account with one. Step 14, versus features, is done: ranked play in
the online services, with results that dedicated servers report, Glicko-2 ratings that matchmaking
pairs by, match history, leaderboards and rematches, and `arcade_duo`'s ranked mode, with matches
that end, a results screen, rematches and standings. Step 9, more online services, is done but for
store accounts: lobbies and friends change as they happen, over Nakama's realtime socket, and
players who meet on the relay then connect directly where their routers let them, through NAT hole
punching. Step 8 is done too: a host sends each player only what they may see, near them, their own,
their team's or what the game decides, within a budget a second. So is step 10: a Mac and an iPhone
each played an Android phone and a PC and stayed in sync, which meets the phase's pass condition.
What is left of Phase 16 waits on accounts: store accounts wait on the stores' accounts, Steam
networking on a Steamworks account, and a check of direct connections between phones on different
networks on a relay on the internet, step 13's other half. Next for the versus online release are
its store builds and signing (Phase 15).

**Versus online release:** what a complete online two-player versus game still needs on Windows,
Macs, Android and iPhones is the milestone of that name, ordered in [#133](https://github.com/jarts301/DreamEngine/issues/133): first store
builds and signing (Android's done), then online play on Apple platforms over IPv6 (done), then reconnecting
and game versions (both done), then running the services for real players (the engine's half
done) and versus features (done). Steps 10 to 14 of Phase 16 come from
it.

| Phase | State | Done | Missing |
|---|---|---|---|
| [0 to 11. Foundations](#phases-0-to-11-foundations) | Done | Layers, modules, renderer, physics, audio, interface, the first game, second backends, profiling and tests | Nothing |
| [12. Features](#phase-12-features) | In progress | Rendering, materials, lights, effects, 2D, compute, characters and input | Mali phones, next; more for characters, as games need it; materials and environment; effects; hand-made levels of detail |
| [13. Tools](#phase-13-tools-for-making-games) | In progress | The SDK, editor v1, its handles and prefabs, the asset database, the release pipeline, and SDK releases from every merge | macOS and Linux SDKs in releases; a binary SDK, `dream` commands for modules, more editor tools, more importers, Play Asset Delivery |
| [14. Apple platforms](#phase-14-apple-platforms-macos-and-ios) | Paused | macOS and iOS, on Metal and on MoltenVK, with their packages and checks | Notarization and TestFlight, waiting on a paid Apple developer account |
| [15. Store readiness](#phase-15-store-readiness) | In progress | Game modules, also on Apple platforms, the store interfaces, saves, localization, text right to left, display modes, a settings menu, text size, subtitles, color-blind filters, on-screen keyboards, graphics quality, consent, analytics, privacy manifests, signed Android releases, installed from Google Play, and icons on every platform from one image | Store modules, signed Windows builds and Steam depots, Linux |
| [16. Online play](#phase-16-online-play) | In progress | Moving packets, with matches on one local network; keeping worlds in sync, with interpolation and prediction; dedicated servers in a Linux container; encrypted traffic; sign-in and matchmaking onto servers through Nakama; rollback, from inputs alone, with fixed-point numbers; security: limits on what players send, inputs checked by the host, and cheaters warned, disconnected and banned; names, friends with what they do, lobbies that start a match together, and servers that verify players; a relay, with rooms joined by a code, for players behind NAT; reconnecting, so a player who drops comes back to the same match; players matched only with their own game version; limits on new connections, health checks, relays in several regions, and files for hosting the services; ranked play: results from servers, skill ratings that matchmaking pairs by, history and leaderboards, and a ranked mode in `arcade_duo` with rematches; lobbies and friends that change as they happen, over Nakama's realtime socket; players connected directly through NAT hole punching, falling back to the relay; each player sent only what they may see; matches checked between Apple devices and others | Store accounts; the services with a cloud provider; Steam networking and physics in rollback |
| [17. More platforms](#phase-17-more-platforms) | Not started | Nothing | Everything |
| [18. Third-person games](#phase-18-third-person-games-in-rich-places) | In progress | Characters, level collision, mouse look, cameras, animation graphs, weapon hits, a renderer for PC graphics cards with upscaling, and levels that load around the player, remember what happened in them and leave out what is out of sight, with handles and prefabs in the editor to fill them, enemies that find ways, see, hear and decide, sound that goes from room to room, with music in layers, bodies that fit the ground and fall limp, skies that follow the sun over drifting mist, light for rooms, plants and water, mesh shaders, textures only as sharp as the view needs, conversations, cinematics, faces and hair, shadows, reflections and light by rays, upscaling that adds up frames, and pictures made between frames | What Vulkan has of these with Direct3D 12, next; camera and image effects; releases for PC and Mac; consoles |

### Phases 0 to 11: foundations

**State:** Done.

**Goal:** a small engine whose parts can all be swapped, proven with a complete game on Windows and
Android.

**Done**

| Area | What works now | Design and guides | Samples |
|---|---|---|---|
| 0. Repository | Layers and the direction they may depend in, the C++20 subset, naming and layout, the first targets, and which licenses are allowed | ADR [0001](adr/0001-layered-architecture.md), [0002](adr/0002-cpp-subset.md), [0003](adr/0003-naming-and-layout.md), [0004](adr/0004-initial-targets.md), [0022](adr/0022-licenses-and-frozen-libraries.md) | — |
| 1. Core | Logging, assertions, `Result`, math, memory, jobs, the clock and configuration | ADR [0005](adr/0005-core-design-choices.md) | All |
| 2. Modules | Interfaces and backends chosen in `dream.toml`, registered by the build, with fallback lists and a check of the layers | ADR [0006](adr/0006-module-system.md) | All |
| 3. Platform and loop | Windows and Android through SDL3, the `App` loop and its lifecycle, files, input actions, and APKs | ADR [0007](adr/0007-platform-and-game-loop.md) | `hello_game` |
| 4. Graphics interface | The `rhi` interface with Vulkan on PC and phones, and Slang shaders | ADR [0008](adr/0008-rhi-and-shaders.md) | `cube` |
| 5. World | Entities with EnTT, events, assets, and scenes in TOML | ADR [0009](adr/0009-world-assets-scenes.md) | `scene_demo` |
| 6. Renderer | A forward renderer with glTF models and textures | ADR [0010](adr/0010-renderer-v1.md) | `render_demo` |
| 7. Physics | 3D with Jolt and 2D with Box2D: bodies, joints, sensors and ray casts at a fixed timestep, with debug drawing | ADR [0011](adr/0011-physics.md) | `physics`, `physics_demo`, `platformer` |
| 8. Audio and interface | Sounds and streamed music with miniaudio; menus and HUDs with RmlUi; debug tools with Dear ImGui | ADR [0012](adr/0012-audio-and-ui.md) | `ui`, `arcade_demo` |
| 9. First game | Toppler, a complete physics puzzle with levels, menus, music and saved progress | ADR [0020](adr/0020-first-game.md) | `toppler` |
| 10. Second backends | Direct3D 11 and 12; the engine's own `impulse` physics and Chipmunk; PortAudio; the engine's own `markup` interface | ADR [0013](adr/0013-directx-and-shader-formats.md), [0014](adr/0014-more-backends-and-libraries.md), [0023](adr/0023-direct3d-12.md) | `arcade_demo`, `toppler`, `physics_demo` |
| 11. Profiling | CPU, memory, engine counters and GPU frame time, in trace files that Perfetto opens | ADR [0015](adr/0015-profiling.md), [0016](adr/0016-profiling-resources.md), [0017](adr/0017-gpu-frame-time.md) | `arcade_demo`, `hello_game` |
| 11. Robustness | Memory budgets; crash reports and minidumps, with a crash to try them | ADR [0018](adr/0018-memory-budgets.md), [0019](adr/0019-crash-reports.md) | `arcade_demo`, `hello_game` |
| 11. Screenshot tests | Frames compared with reference pictures on every graphics backend | ADR [0021](adr/0021-screenshot-tests.md) | `cube`, and every other sample with a picture |
| 11. Assets | Textures cooked to KTX2, PC packages with one archive, and hot reload of shaders, models and textures | ADR [0024](adr/0024-texture-cooking.md), [0025](adr/0025-hot-reload.md) | `materials`, `render_demo` |

**Missing:** nothing.

**Pass condition:** Toppler plays from start to end on Windows and Android, and second backends run
the same games. Met.

### Phase 12: features

**State:** In progress. Mali phones come next; more for characters waits for a game that needs it.

**Goal:** the features games most often need, each as a module or a renderer setting.

**Done**

| Area | What works now | Design and guides | Samples |
|---|---|---|---|
| Rendering base | The OpenGL backends; render targets; HDR with PBR Neutral tone mapping; the renderer as a module | ADR [0026](adr/0026-opengl.md), [0027](adr/0027-render-targets.md), [0028](adr/0028-hdr-and-tone-mapping.md), [0030](adr/0030-renderer-module.md) | `render_targets`, `render_demo` |
| Shadows | Cascaded shadows from the sun, which give way from one cascade to the next by a fine dither, with fewer samples on phones | ADR [0029](adr/0029-directional-shadows.md), [0041](adr/0041-cascade-blending-battery-limit-and-allocations.md), [0077](adr/0077-lighter-sun-shadows-on-mali.md) | `shadows` |
| Performance | Frustum culling; instancing; levels of detail, made at build time; almost no heap allocations per frame; a frame limit on battery | ADR [0031](adr/0031-frustum-culling.md), [0032](adr/0032-instancing-and-lods.md), [0041](adr/0041-cascade-blending-battery-limit-and-allocations.md), [0042](adr/0042-cooked-levels-of-detail.md) | `forest` |
| Materials | Metallic-roughness PBR with normal, occlusion and emissive maps; transparent, cut-out and double-sided surfaces | ADR [0033](adr/0033-pbr-materials-and-normal-maps.md), [0034](adr/0034-transparency.md), [Materials](guides/materials.md) | `materials` |
| Material shaders | Games' own shaders for their Blender materials, which move vertices, change the surface or finish the lit color, with parameters set by name in files, scenes and code, four numbers for each entity, and each pixel's place on the model | ADR [0143](adr/0143-material-shaders.md), [0156](adr/0156-four-numbers-for-each-entity.md), [Material shaders](guides/material-shaders.md) | `material_shaders` |
| Wind | One wind for a scene, with gusts that cross it, which every material shader can read | ADR [0147](adr/0147-wind.md), [Material shaders](guides/material-shaders.md#wind) | `material_shaders` |
| Lights | Point and spot lights: 16 with `forward`, 256 with `forward_plus`; shadows from spot and point lights, kept while nothing they see changes, read with fewer samples on phones; lit shaders without lights' shadows for frames with none in view | ADR [0037](adr/0037-point-and-spot-lights.md), [0059](adr/0059-spot-light-shadows.md), [0060](adr/0060-point-light-shadows.md), [0061](adr/0061-keeping-light-shadows.md), [0062](adr/0062-fewer-light-shadow-samples.md), [0063](adr/0063-light-shadow-shader-variants.md), [Lighting](guides/lighting.md) | `lights` |
| Environment | Lighting and reflections from HDR images, drawn as the sky; bloom | ADR [0040](adr/0040-environment-lighting-and-bloom.md), [Environment](guides/environment.md) | `environment` |
| Picking models | `pick_model`, which finds the model under a finger or the mouse, without physics | ADR [0149](adr/0149-picking-models.md), [Input](guides/input.md#touching-things-in-3d) | `ui` |
| Fog | A haze over what is far, or mist lying low, over models, the sky, particles and trails, with a glow toward the sun | ADR [0146](adr/0146-fog.md), [Fog](guides/fog.md) | `fog` |
| Particles | On the CPU: fire, smoke, sparks, one-off bursts; color, opacity, size and speed following curves over their life; flipbook textures; effect files shared between scenes, reloaded while the game runs; trails behind particles and moving entities; soft particles that fade before surfaces | ADR [0038](adr/0038-particles.md), [0054](adr/0054-particle-curves.md), [0055](adr/0055-particle-flipbooks.md), [0056](adr/0056-particle-effect-files.md), [0057](adr/0057-trails.md), [0058](adr/0058-soft-particles.md), [Particles](guides/particles.md) | `particles` |
| Particles on the GPU | A `gpu` module, listed first by default, moving tens of thousands and their trails with compute shaders, each burst from its own place, falling back to `cpu` where the device can't | ADR [0066](adr/0066-gpu-particles.md), [0067](adr/0067-gpu-trails.md), [0070](adr/0070-gpu-bursts-in-place.md), [Particles](guides/particles.md) | `gpu_particles`, `characters` |
| 2D | Sprites, sprite-sheet animation, tile maps with collisions, pixel art kept crisp; parallax backgrounds that repeat, 9-slice sprites and animated tiles; atlases packed at build time | ADR [0039](adr/0039-sprites-and-tile-maps.md), [0049](adr/0049-parallax-9-slice-y-sorting-and-animated-tiles.md), [0052](adr/0052-sprite-atlases.md), [2D games](guides/sprites.md) | `platformer` |
| Top-down 2D | Sorting by height; levels from the Tiled map editor; a renderer for 2D alone | ADR [0049](adr/0049-parallax-9-slice-y-sorting-and-animated-tiles.md), [0050](adr/0050-tiled-maps.md), [0053](adr/0053-sprites-renderer.md), [2D games](guides/sprites.md) | `top_down` |
| Compute | Compute shaders and storage buffers on all six graphics APIs, the barriers placed by the engine | ADR [0064](adr/0064-compute-shaders.md), [Compute](guides/compute.md) | `compute` |
| Skeletal animation | Clips with fades between them, skinned on the GPU; clips built at build time | ADR [0036](adr/0036-skeletal-animation.md), [0072](adr/0072-clips-built-at-build-time.md), [Animation](guides/animation.md) | `animation` |
| Characters | Root motion carrying characters on with their feet planted; animation events, such as footsteps, from a file beside the model; joints sent once a frame, with characters sharing a mesh drawn together, for crowds | ADR [0068](adr/0068-root-motion.md), [0069](adr/0069-animation-events.md), [0071](adr/0071-joints-once-per-frame.md), [Animation](guides/animation.md) | `characters` |
| Gamepads | Analog sticks and triggers bound to actions, tried with an Xbox 360 controller on the PC and a PS4 controller on a phone | ADR [0035](adr/0035-gamepads.md), [Input](guides/input.md) | `input` |
| Menus and rebinding | Menus stepped through with a gamepad's d-pad and buttons; actions rebound by players while the game runs, and kept | ADR [0073](adr/0073-menu-focus-navigation.md), [0074](adr/0074-rebinding-actions.md), [Input](guides/input.md) | `ui` |
| Aiming cursor | An on-screen cursor that a stick aims, for games aimed with the pointer | ADR [0075](adr/0075-aiming-cursor.md), [Input](guides/input.md) | `toppler` |
| Phones | Lighter shadows, lighting and particles on Mali GPUs; filtered shadows on every Vulkan GPU; buffer writes that Mali GPUs with OpenGL ES no longer fail | ADR [0076](adr/0076-lighter-light-shadow-lookups-on-mali.md), [0077](adr/0077-lighter-sun-shadows-on-mali.md), [0078](adr/0078-half-precision-lighting-on-mali.md), [0079](adr/0079-lighter-gpu-particles-on-mali.md), [0080](adr/0080-gpu-particles-as-instances.md), [0081](adr/0081-filtered-shadows-on-every-vulkan-gpu.md), [0082](adr/0082-buffer-writes-on-mali-opengl-es.md) | `lights`, `shadows`, `gpu_particles`, `physics` |
| Feature samples | A sample for each feature that can be seen, most built with their checks from one template | ADR [0051](adr/0051-feature-samples.md) | `materials` is a short one to copy |

**Missing, in the order planned**

| # | Area | What is missing | Builds or waits on |
|---|---|---|---|
| 1 | Characters | Layers that add to those under them, and cloth that folds (blend trees came with Phase 18's [step 1](adr/0161-animation-graphs.md), [inverse kinematics](adr/0183-inverse-kinematics.md) with step 4, and [morph targets](adr/0198-shape-keys.md) with step 6) | ADR [0036](adr/0036-skeletal-animation.md), [0068](adr/0068-root-motion.md), [0069](adr/0069-animation-events.md), [0071](adr/0071-joints-once-per-frame.md), [0072](adr/0072-clips-built-at-build-time.md) |
| 2 | Mali phones | `gpu` particles on Mali GPUs with OpenGL ES, whose trails still read their points in the vertex shader; the particles are read as instances. Timings with OpenGL ES on Mali GPUs from before ADR 0082, which made the lights sample about five times faster there, are to be measured again | ADR [0066](adr/0066-gpu-particles.md), [0079](adr/0079-lighter-gpu-particles-on-mali.md), [0080](adr/0080-gpu-particles-as-instances.md), [0082](adr/0082-buffer-writes-on-mali-opengl-es.md) |
| 3 | Materials and environment | Reflection probes for interiors, environments prepared at build time, order-independent transparency, antialiased cut-outs; for material shaders, textures of their own, and reading what is behind a surface | ADR [0033](adr/0033-pbr-materials-and-normal-maps.md), [0034](adr/0034-transparency.md), [0040](adr/0040-environment-lighting-and-bloom.md), [0143](adr/0143-material-shaders.md) |
| 4 | Effects | Sorted blended particles in the `gpu` module, and soft particles cheap enough for Mali phones | ADR [0038](adr/0038-particles.md), [0058](adr/0058-soft-particles.md), [0066](adr/0066-gpu-particles.md), [0067](adr/0067-gpu-trails.md) |
| 5 | Levels of detail | Hand-made versions, such as glTF's `MSFT_lod`, taking priority over made ones | ADR [0032](adr/0032-instancing-and-lods.md), [0042](adr/0042-cooked-levels-of-detail.md) |

**Notes**

- The order puts first what stops a game from being made or shipped. Characters that move, and
  gamepads for menus and aiming, are done; next come frame rates on Mali phones, whose GPU was the
  slow part in every measurement of this phase.
- Sorting lights on the GPU is set aside: on the CPU it costs a phone 0.3 to 1.2 ms with 245
  lights, and the slower phone's GPU is its slow part (ADR [0065](adr/0065-light-sorting-stays-on-the-cpu.md)).
- Every sample there was on 2026-12-07 was checked that day on the Galaxy A52s's Adreno 642L, the
  Redmi Note 10S's Mali-G76 and the Galaxy A57's Xclipse 550; they draw the same.
- Not yet given a place in any phase, though sections 2 and 3 name them: lit sprites,
  visual effects beyond particles, and very large worlds, with spatial structures and streaming.

**Pass condition:** every feature that can be seen has a sample whose picture matches on the five
PC graphics backends, and, for rendering features, on an Adreno, a Mali and an Xclipse phone with
Vulkan and OpenGL ES.

### Phase 13: tools for making games

**State:** In progress. The main parts are done; the rest comes as games need it.

**Goal:** everything around the engine that making and releasing a game takes.

**Done**

| Area | What works now | Design and guides | Samples |
|---|---|---|---|
| Installable SDK | The engine's sources, installed with `cmake --install`; `find_package(DreamEngine)`; `dream new <name>` with a project template; games in their own repositories; `dream update`, which keeps a game's `vcpkg.json` and `find_package` in step with its SDK | ADR [0045](adr/0045-installable-sdk.md), [0113](adr/0113-dream-update.md) | `template` |
| Editor: scenes | `dream_editor`, a program built on the engine with its interface in Dear ImGui: a scene view from a camera of its own, where a click selects; an entity tree; an inspector, with components describing their fields through a reflection registry, and a game's own components edited by their values' types; saving to TOML, keeping its order, with undo | ADR [0046](adr/0046-editor-v1.md) | — |
| Editor: play and panels | Play, which builds and starts the game and sends it each save through hot reload; panels as `editor_panel` modules over `debug_ui`, so a project can add its own | ADR [0046](adr/0046-editor-v1.md) | — |
| Editor: filling scenes | `editor_tool` with `handles`, which move, turn and scale with snapping and put things on surfaces, and `null`; selecting several, copying between scenes, and prefabs with a panel of their own | ADR [0175](adr/0175-prefabs.md), [0176](adr/0176-editor-tools.md), [The editor](guides/editor.md) | `places` |
| Asset database | The build records every asset, what it needs, its bundle, and the platform and cooker it was built for, and fails for a file that names a missing one | ADR [0047](adr/0047-asset-database-and-bundles.md) | All with assets |
| Asset bundles | Assets shipped apart, on PC in archives of their own, read through the `asset_source` interface's `bundles` module while mounted | ADR [0047](adr/0047-asset-database-and-bundles.md) | `scene_demo` |
| Texture cookers | A cooker for each format, chosen per platform: KTX2 with UASTC or ETC1S, or none; for PNG files and for the images inside `.glb` models, each cooked as its materials use it; reading them is the `texture_decoder` module | ADR [0043](adr/0043-crash-uploads-and-texture-cookers.md), [0044](adr/0044-code-health-review.md), [0144](adr/0144-textures-inside-models.md) | `materials`, `render_demo` |
| Versions | The engine's from each merge, numbered by its pull request's release label, which a check requires on every pull request, with upgrade notes for games in every breaking one (ADR [0110](adr/0110-sdk-releases-from-every-merge.md)); before that, from `engine-v<version>` tags checked against `CMakeLists.txt`; each game's from `v<version>`, in the game, its log, its crash reports, its Windows file properties and its Android `versionName` and `versionCode` | ADR [0048](adr/0048-release-pipeline.md) | — |
| Release builds | `<game>_release`, the package or APK and bundle, with its symbols in an archive apart, uploaded to Sentry when a game sets it up and in the Android bundle for Google Play; `<game>_aab` | ADR [0048](adr/0048-release-pipeline.md) | — |
| Android release signing | Releases and bundles signed with an upload key kept outside every repository, which `dream upload-key` makes and `DREAM_ANDROID_SIGNING` names, for Play App Signing; target API 36; checked with Toppler Valley, installed from Google Play's internal testing on an Android 17 phone ([#118](https://github.com/jarts301/DreamEngine/issues/118)) | ADR [0136](adr/0136-android-release-signing.md); the [guide](guides/google-play.md) | — |
| Release workflows | The engine's, which publishes an SDK beta from every merge that gives games something, and a stable release when a checked beta is promoted, with a tag from the owner's PC if a workflow file changed since, deleting the betas of every number already stable; and one in each game from `dream new`, on a self-hosted runner, with the SDK the runner has; Toppler Valley's downloads a release's. Actions named by commit and moved monthly by Dependabot, downloads checked, and tried again when a server doesn't answer, installing packages stopped after five minutes if it hangs, and the workflows and scripts checked in CI by actionlint, zizmor and ShellCheck. Libraries' licenses checked in CI, and their published vulnerabilities, and the actions', every day; every release lists its own. The tests under sanitizers and the fuzzers on Linux, for every pull request, and the fuzzers for longer twice a week, with what the first two of those found corrected, in Basis Universal by its own authors; all of the Windows build's tests under AddressSanitizer every week. Pull requests don't wait for the samples' GPU checks, which no runner can run: the full checks build them every night, and Promote refuses a beta that hasn't passed them. Their Windows build reuses what `main` last compiled, which the full checks and releases never do | ADR [0048](adr/0048-release-pipeline.md), [0110](adr/0110-sdk-releases-from-every-merge.md), [0140](adr/0140-workflow-safety.md), [0141](adr/0141-checking-libraries.md), [0142](adr/0142-sanitizers-and-fuzzing.md), [0145](adr/0145-libraries-of-each-release.md), [0153](adr/0153-full-checks-before-a-stable.md), [0154](adr/0154-compiler-cache.md); the [plan](release-plan.md) | — |

**Missing, in the order planned**

| # | Area | What is missing | Builds or waits on |
|---|---|---|---|
| 1 | SDK releases | The release plan's last step: macOS and Linux SDKs in releases, and `dream sdk install`, which downloads one | The [plan](release-plan.md); Linux (Phase 15); a macOS SDK built on a Mac by hand, since CI has none (ADR [0124](adr/0124-apple-checks-on-a-mac.md)) |
| 2 | SDK | A binary SDK, if first builds get too slow; a `dream` command that adds modules; a Linux SDK | ADR [0045](adr/0045-installable-sdk.md); Linux, from Phase 15 |
| 3 | Editor | An asset browser, editing 2D scenes from a 2D camera, and field descriptions for the remaining components | ADR [0046](adr/0046-editor-v1.md) |
| 4 | Assets | Importers for FBX and audio, Play Asset Delivery packs on Android, and bundles downloaded on demand | ADR [0047](adr/0047-asset-database-and-bundles.md) |

**Notes**

Optional, for the future, when a store or a direct download needs one: **installers.** None are
made now, since Steam installs from depots, GOG makes its own, and a zip suits itch.io. Each would
be a `<game>_installer` target, from the release's package, like `<game>_release`. The options,
with their licenses:

| Tool | License | Fits |
|---|---|---|
| NSIS | zlib, permissive | A plain `.exe` installer for direct downloads; no conditions at all |
| Inno Setup | Permissive, zlib-style; since 6.5.0 its makers ask commercial users to buy a license, without requiring it | The same, with a friendlier scripting language |
| WiX Toolset | Source under MS-RL; using its releases to make money needs its Open Source Maintenance Fee above US$10,000 a year in revenue | MSI packages, which some stores and companies want |
| MSIX | Microsoft's format | The Microsoft Store; needs a code-signing certificate |

**Pass condition:** none was set; each row is finished on its own.

### Phase 14: Apple platforms, macOS and iOS

**State:** Paused. Games run on both; what is left waits on things outside the code, so Phase 15
goes on first.

**Goal:** games on Macs with Apple silicon and on iPhones, through MoltenVK first and then a native
`metal` backend.

**Done**

| Area | What works now | Design and guides | Samples |
|---|---|---|---|
| Ahead of the phase | `sdl3` on macOS and iOS, with windows, input, touch and gamepads; `miniaudio` on CoreAudio; pausing, resuming, losing the surface and low memory, written for Android; safe areas reported to games; Slang, which compiles to Metal as well | ADR [0007](adr/0007-platform-and-game-loop.md), [0008](adr/0008-rhi-and-shaders.md), [0012](adr/0012-audio-and-ui.md), [0035](adr/0035-gamepads.md) | `hello_game`, `input` |
| macOS on MoltenVK | `macos-debug` and `macos-release` presets for Apple silicon, in the engine and the game template; windows that draw into a Metal layer; the `vulkan` module on MoltenVK; a `[modules.macos]` table in every configuration, without OpenGL; the crash handler, process statistics and heap counting on Apple platforms; all tests pass, and every sample's picture matches its reference on an M1 Pro | ADR [0084](adr/0084-macos-on-moltenvk.md) | All |
| Mac `.app` packages | `<game>_package` makes a signed `.app` carrying the Vulkan loader and MoltenVK, so players need no Vulkan SDK; `<game>_release` zips it, with its `.dSYM` apart | ADR [0085](adr/0085-mac-app-packages.md) | — |
| Mac icons and textures | `dream_add_game`'s `ICON` becomes the `.app`'s icon, as it does on Windows and Android since (Phase 15); cooked textures load as ASTC 4x4 on Apple silicon | ADR [0086](adr/0086-mac-icons-and-textures.md) | `materials`, for the textures |
| Apple silicon only | No universal binaries for Intel Macs, and packages carry arm64 code alone | ADR [0087](adr/0087-apple-silicon-only.md) | — |
| iOS on MoltenVK | `ios-arm64` and `ios-simulator` presets for iOS 16.3, in the engine and the game template; MoltenVK linked into the program; a `[modules.ios]` table in every configuration; `.app` and `.ipa` packages with icons, signed from settings outside the repository; played in the Simulator, with touch and safe areas, and on an iPhone 11 | ADR [0088](adr/0088-ios-on-moltenvk.md) | `toppler` |
| iOS on a device | An `orientation` setting in `[app]`, for iOS and Android; pausing, resuming and losing the surface checked on an iPhone 11; menus dimming past the safe area | ADR [0089](adr/0089-orientation-and-the-ios-lifecycle.md) | `toppler` |
| Metal on the Mac | A `metal` graphics module, with shaders compiled by Slang to the Metal Shading Language, compute shaders and storage buffers; a `_metal_check` for every sample with a picture, each matching its reference on an M1 Pro under Metal's validation | ADR [0090](adr/0090-metal.md) | All with a picture; `compute` for storage buffers |
| Metal first | `metal` listed before `vulkan` in every Mac and iPhone table, MoltenVK packaged only for games that list `vulkan`; shaders compiled into Metal libraries at build time, a first start three times faster; played on an iPhone 11 and in the Simulator; Metal using about a quarter less CPU than MoltenVK, for the same GPU time | ADR [0091](adr/0091-metal-first.md) | `toppler` |
| Apple releases | `<game>_release` on Macs and iPhones keeps symbols apart, as on Windows and Android: the `.app` zipped, or the `.ipa`, with the program stripped, and its `.dSYM` in a symbols zip beside it | ADR [0085](adr/0085-mac-app-packages.md), [0088](adr/0088-ios-on-moltenvk.md) | — |
| Apple checks on a Mac | Checks run by hand on a Mac before merging Apple, renderer or shared changes, not in CI: the `macos-debug` build and tests, every sample's Metal and MoltenVK checks against their references with `tools/mac_checks.py`, and each sample's checks in the Simulator with `tools/iphone_checks.py --simulator`; GitHub's macOS runners were tried and set aside, and a self-hosted runner was ruled out for a public repository | ADR [0124](adr/0124-apple-checks-on-a-mac.md) | All with a check |
| Checks on an iPhone | Every sample's Metal and MoltenVK checks run on an iPhone 11 with `tools/iphone_checks.py`, at full resolution and in landscape, each sample's two pictures matching; start times logged with the first frame, Metal's 20 to 110 ms in the feature samples against MoltenVK's 20 to 210 ms | ADR [0092](adr/0092-iphone-checks.md) | All with a picture |

**Missing, in the order planned**

| # | Area | What is missing | Builds or waits on |
|---|---|---|---|
| 1 | Notarization ([#120](https://github.com/jarts301/DreamEngine/issues/120)) | Mac builds signed with a Developer ID certificate and notarized, which macOS needs to open a game downloaded outside the store | A paid Apple Developer Program account, which there isn't yet: the free personal team signs builds for one's own iPhone, but issues no Developer ID certificate and can't notarize |
| 2 | TestFlight ([#121](https://github.com/jarts301/DreamEngine/issues/121)) | `.ipa` files signed for distribution and uploaded to App Store Connect, for testers; the same uploads serve App Review in Phase 15's store build artifacts | The same paid account, and an app record in App Store Connect |

**Notes**

Store services wait for Phase 15, which makes game modules and the store interfaces, and writes
Game Center, StoreKit and iCloud modules over them on both Apple platforms.

**Pass condition:** Toppler and the render demo match their screenshot references on a Mac and an
iPhone, and Toppler goes through TestFlight.

### Phase 15: store readiness

**State:** In progress. The player-facing basics are done. Left are the store modules and store
builds, much of which waits on developer accounts and the stores' SDKs, and Linux; online play
(Phase 16) goes on meanwhile.

**Goal:** games ready for Steam, Google Play, the App Store and the Mac App Store, on Windows,
Android, macOS and iOS.

**Done**

| Area | What works now | Design and guides | Samples |
|---|---|---|---|
| Crash uploads | `crash_upload` with `sentry`, `backtrace` and `null`, ahead of the phase | ADR [0043](adr/0043-crash-uploads-and-texture-cookers.md) | — |
| Android App Bundles | Built by `<game>_aab`, ahead of the phase | ADR [0048](adr/0048-release-pipeline.md) | — |
| Game modules | Proprietary SDKs live in games alone. `dream_add_game`'s `MODULE_DIRS`, found before the engine's `modules`; Android libraries, resources and manifest elements declared by modules; checked also by a module in Toppler Valley on Windows and Android | ADR [0083](adr/0083-proprietary-sdks-in-game-modules.md), [0093](adr/0093-game-module-folders.md) | `hello_game` |
| Achievements and billing | The first two store interfaces, with `null` and `local` backends, and the runtime's `Achievements` and `Billing`; Toppler Valley uses the `local` ones | ADR [0094](adr/0094-store-services.md) | `stores` |
| Leaderboards and cloud saves | The next two, with conflicts between devices' saves for the game to resolve | ADR [0095](adr/0095-leaderboards-and-cloud-saves.md) | `stores`, `saves` |
| Presence and ads | The last two; ads stay unpersonalized until the game says the player consented | ADR [0096](adr/0096-presence-and-ads.md) | `stores` |
| Saves | `save_storage` with `local_files`, two copies of each slot with checksums, and `null`; files that can't be read, or a full disk, never cost the player the ones kept; the runtime's `Saves`, which upgrades old save formats step by step and copies saves to `cloud_saves` | ADR [0097](adr/0097-saves.md) | `saves` |
| Localization | `localization` with `po`, gettext's files, and `null`; the runtime's `Localization`, which starts in the system's language, falls back to the default language's text, fills in placeholders and chooses plural forms | ADR [0098](adr/0098-localization.md) | `localization` |
| Display modes | Windowed, borderless and exclusive full screen with the screen's resolutions, as sharp and as large as the desktop on Retina Macs, as optional platform capabilities `sdl3` has on desktops; `set_vsync` on Vulkan, Direct3D 11 and 12, and OpenGL; the runtime's `Display`, which applies the player's choice at once and keeps it in `user:/settings/display.toml` | ADR [0099](adr/0099-display-modes.md) | `display`, `settings_menu` |
| Translated UI documents | Elements marked `data-text="key"` show their key's text, translated again in place when the language changes, with the language's font loaded | ADR [0100](adr/0100-translating-ui-documents.md) | `ui`, `settings_menu` |
| Settings menu | The runtime's `SettingsMenu` over a document the engine ships, with display mode, resolution, vsync, volumes and language, kept between runs | ADR [0101](adr/0101-settings-menu.md) | `settings_menu` |
| Text size and subtitles | `UserInterface::set_text_scale`, which grows text sized in em; documents that scroll what doesn't fit, by wheel, finger or focus; the runtime's `Subtitles`; their rows in the settings menu, where the text size's stays under the finger that changes it | ADR [0102](adr/0102-text-size-and-subtitles.md) | `accessibility` |
| Color-blind filters | `Renderer::set_color_filter`, over the scene and the interface, for protanopia, deuteranopia and tritanopia, with a strength; a view of the game as these players see it; their row in the settings menu | ADR [0103](adr/0103-color-filters.md) | `color_vision` |
| On-screen keyboards | The system's on phones and tablets, with the keys each text field needs, the picture slid to keep the field in sight, and the field left once it is put away; the engine's own `OnScreenKeyboard` for gamepads where the system has none, or for every field, as a document a game can replace | ADR [0104](adr/0104-on-screen-keyboards.md), [Input](guides/input.md) | `text_fields` |
| Phones | `vibration` with `sdl3_haptic` for Android, `core_haptics` for iPhones, not yet tried on one, and `null`; `App::vibrate`; `[app] hide_system_bars`, without the status and navigation bars | ADR [0155](adr/0155-vibration-and-system-bars.md), [Input](guides/input.md) | `input` |
| Graphics quality | Low, Medium and High presets that change while the game runs, with the 3D scene drawn smaller than the window, smaller shadows and no bloom; the engine's own choice for a first run, from a measurement of the GPU in the background with the `benchmark` modules `shading` and `null`; a limit on frames a second; their rows in the settings menu | ADR [0105](adr/0105-graphics-quality.md) | `quality` |
| Game modules on Apple platforms | `APPLE_FRAMEWORKS` in `dream_add_module`; Objective-C++ in `.mm` sources and Swift in `.swift` ones, built for the game's platform; Info.plist keys and entitlements from a module's `ios` and `macos` folders, merged into packages, an iPhone's checked against its provisioning profile; checked with the hello game's module and Toppler Valley's on a Mac, an iPhone 11 and the Simulator | ADR [0106](adr/0106-apple-game-modules.md) | `hello_game` |
| Right-to-left text and Apple displays | Arabic, Hebrew, Persian and Urdu in `rmlui`, in Unicode's order and with letters joined, and the engine's own menus mirrored for them; vsync on Metal; the Mac's own full screen followed and saved; 120 Hz allowed on ProMotion iPhones, not yet tried on one | ADR [0107](adr/0107-right-to-left-text-and-mac-displays.md) | `display`, `settings_menu` |
| Consent and analytics | `consent` with `null` and `local`, and the runtime's `Consent`, which keeps the player's answers about analytics, crash reports and personalized ads, with nothing sent until they agree; `analytics` with `null`, `local_log` and `posthog`, and the runtime's `Analytics`; their rows in the settings menu; HTTP requests from Macs and iPhones | ADR [0108](adr/0108-consent-and-analytics.md) | `privacy` |
| Privacy on each platform | A privacy manifest in each Mac and iPhone package, merged from what the engine and each module declare; crash reports in the player's data folder in packaged Mac apps, uploaded from there and from the iPhone Simulator; HTTP requests on Linux through the system's libcurl | ADR [0109](adr/0109-privacy-on-each-platform.md) | `privacy` |
| Icons on every platform | `dream_add_game`'s `ICON`, one square PNG, becomes the Windows program's icon, which Explorer, the taskbar and the window show, and Android's adaptive icon at each density in the APK and the App Bundle, as it did Apple's; made at build time by the engine's own `dream_icon_cook`, again when the image changes, with an error that says why an image can't be used; a game that names none has the engine's icon, which its owner provided | ADR [0138](adr/0138-icons-on-windows-and-android.md), [0086](adr/0086-mac-icons-and-textures.md) | All |

**Missing, in the order planned**

| # | Area | What is missing | Builds or waits on |
|---|---|---|---|
| 1 | First store modules | In Toppler Valley: Steam achievements on Windows; Play Games achievements and Play Billing on Android; Game Center achievements and leaderboards and StoreKit purchases on iOS and macOS, checked in App Store Connect's sandbox. Steam Cloud and Play Games saved games as `cloud_saves` modules, and iCloud on iOS and macOS; Google's `ump` form and Apple's tracking prompt as `consent` modules, once a game shows ads (ADR [0108](adr/0108-consent-and-analytics.md)) | ADR [0094](adr/0094-store-services.md), [0095](adr/0095-leaderboards-and-cloud-saves.md), [0096](adr/0096-presence-and-ads.md); the developer accounts, the stores' test products and, for Steam and Play, the SDKs downloaded there; an AdMob account for `ump` |
| 2 | Store build artifacts ([#119](https://github.com/jarts301/DreamEngine/issues/119), [#121](https://github.com/jarts301/DreamEngine/issues/121)) | Android's are done (ADR [0136](adr/0136-android-release-signing.md)). Left are Play feature checks, Steam depots, and code signing for Windows, which SmartScreen warns about without; uploads to App Store Connect for TestFlight and review, Mac App Store packages, and notarized Mac builds for Steam and direct downloads | ADR [0048](adr/0048-release-pipeline.md), [0085](adr/0085-mac-app-packages.md), [0088](adr/0088-ios-on-moltenvk.md); for Apple's, the paid account Phase 14 waits on |
| 3 | Linux | Made a tested platform, for Steam Deck | It builds; CI tests what needs no window, graphics or sound (ADR [0142](adr/0142-sanitizers-and-fuzzing.md)) |

**Notes**

Store SDKs are proprietary, so they live in games, never in the engine (ADR [0083](adr/0083-proprietary-sdks-in-game-modules.md)): the engine gives
the interfaces, their `null` and `local` backends, and the means for a game to add modules of its
own. Toppler Valley, a game in a private repository of its own, made with `dream new`, is where the
store modules are written and checked, on Steam, Google Play, the App Store and the Mac App Store.
Apple's store services are system frameworks, so only Apple's terms limit them, not the license
policy; they are still game modules, as the other stores' are, so every store's modules live in one
place.

**Pass condition:** Toppler Valley, with its store modules, passes Steam Deck Verified checks, the
Google Play pre-launch report, and App Review for iOS and the Mac App Store.

### Phase 16: online play

**State:** In progress. Steps 1 to 4, 6 to 8, 10 to 12 and 14 are done, with step 5's rollback:
accounts, bans, friends and lobbies, a relay, reconnecting, game versions, and ranked play, in the
online services and in `arcade_duo`. So is the engine's half of step 13, running the services, and
step 9 but for store accounts: Nakama's realtime socket, over which lobbies and friends change as
they happen, and players who meet on the relay connected directly through NAT hole punching.
Step 8 sends each player only what they may see. Steps 10 to 14 came from what a versus game needs
([#133](https://github.com/jarts301/DreamEngine/issues/133)). The pass condition is met. What is
left waits on accounts: step 13's other half, a copy with a cloud provider, waits on an account with
one, store accounts on the stores' accounts, and Steam networking on a Steamworks account.

**Goal:** players in the same match over a network, through interfaces a game takes only as it
needs them.

**Done**

| Area | What works now | Design and guides | Samples |
|---|---|---|---|
| Moving packets | `net_transport` with `enet`, UDP through ENet over IPv4 and IPv6 (enet6, ADR 0125), `loopback`, within one program for tests, and `null`; reliable and unreliable messages on channels; hosts on the local network found by a search; the runtime's `Network`, which makes any transport a worse network with `[network.simulate]`'s latency, jitter and loss; a match between two phones over Wi-Fi, each hosting in turn | ADR [0114](adr/0114-net-transport.md), [Networking](guides/networking.md) | `arcade_duo` |
| Keeping worlds in sync | `net_replication` with `snapshot`, deltas from the state each guest confirmed and inputs sent with the ones before, and `null`; the runtime's `Replication`: `Replicated` entities and the game's own components with codecs, others' entities shown smoothly 100 ms behind, a player's own predicted, replayed after each state and corrected smoothly, and entities a guest makes at once taken over by the host's; checked at 150 ms round trips and 5% loss, about 7 KB a second for `arcade_duo` | ADR [0115](adr/0115-net-replication.md), [Networking](guides/networking.md) | `arcade_duo` |
| Dedicated servers | `platform: headless`, with real files, which runs until Ctrl+C or SIGTERM; `dream_add_game(... SERVER)`, which builds `<game>_server` from `[modules.server]` with `[server]`'s settings over the game's; settings given when a program starts, on its command line or in `DREAM_SETTINGS`; the `linux-server` preset and `tools/server/Dockerfile`, a Linux container with only the libraries servers use, which keeps its crash reports in its volume and whose build gives the symbols that read them; CI builds it, plays a match against it, crashes it and reads its report | ADR [0117](adr/0117-dedicated-servers.md), [0157](adr/0157-server-crash-reports.md), [Dedicated servers](guides/dedicated-servers.md) | `arcade_duo` |
| Encrypted traffic | `net_crypto` with `sodium` (libsodium) and `null`; the runtime's `EncryptedTransport`, around any transport: keys agreed for each connection, a host's lasting identity, which players can insist on with `network.encryption.server_key` and a server keeps in `key_file`, and every message sealed, so changed, repeated or unencrypted ones are dropped; 25 bytes a message; CI checks a container server's key and refuses another | ADR [0118](adr/0118-encrypted-transport.md), [Networking](guides/networking.md), [Dedicated servers](guides/dedicated-servers.md) | `arcade_duo` |
| Rollback | `net_rollback` with `inputs` and `null`: every player's program runs the whole game from every player's inputs, guessing the others' until they come and playing the frames since again when a guess was wrong; the runtime's `Rollback`, which saves and loads the game's state through the game's functions, sends inputs unreliably with the ones not yet confirmed, paces the program that runs ahead, and compares checksums to find a game that isn't deterministic; `core::Fixed`, `FixedVec2` and `DeterministicRandom`, the same on every machine; checked at 150 ms round trips and 5% loss, with both fights alike to the frame | ADR [0120](adr/0120-rollback.md), [Rollback](guides/rollback.md) | `rollback_duel` |
| Security | Server authority, with what each player sends checked: the runtime's `Network` limits each player's messages, bytes and largest message when hosting (`[network.limits]`); `Replication` plays inputs at the game's speed, dropping a speed hack's extra ones, and `reject_input` refuses what a game's `on_input` finds impossible; rollback refuses inputs from too far ahead and reports desyncs; `anti_cheat` with `server` and `null` scores each player's reports, warns, then disconnects, and the runtime's `AntiCheat` joins it to the network; `arcade_duo`'s host checks every throw's origin, direction and timing, and a check plays a cheating guest beside an honest one; every message reader is tested with thousands of broken and hostile messages; session tokens and room keys come from the system's randomness; error messages leave sessions and keys out of the addresses they name; KTX2 and glTF files that lie about their sizes are refused, and libraries with published vulnerabilities are patched | ADR [0121](adr/0121-security.md), [0139](adr/0139-secrets-and-untrusted-sizes.md), [Security](guides/security.md) | `arcade_duo` |
| Online services | `online_services` with `nakama`, over Nakama's HTTP API on a thread of its own, `local` for tests, and `null`; the runtime's `OnlineServices`; sign-in with a device's id; matchmaking in a Lua module for Nakama, `tools/online/modules/dream.lua`, which puts two players of a mode on a free dedicated server and gives them its address and key; servers offering themselves with Nakama's HTTP key; `tools/online/docker-compose.yml` with Postgres, Nakama and the game's servers; the `headless` platform's HTTP requests; CI plays a match found through Nakama in containers | ADR [0119](adr/0119-online-services.md), [Online services](guides/online-services.md) | `arcade_duo` ("Play online") |
| Accounts, friends and lobbies | `online_services` gains names, unique and chosen by players; friends asked by name, accepted, removed and blocked, with what each does (online, in a lobby, playing); lobbies, listed or joined by a 5-letter code or an invite, with members, ready, the owner's data and chat, whose owner starts them on one free server together; servers that learn a player's account from the session the player sends over the encrypted connection; bans, which keep a player from signing in, matchmaking and lobbies; all through RPCs of the Nakama module, polled over HTTP, and in `local` for checks. `anti_cheat`'s `ban_minutes` bans a kicked player's account. `arcade_duo` has "With a friend", and checks play a lobby and ban a cheater, locally and through Nakama in CI | ADR [0122](adr/0122-accounts-friends-lobbies.md), [Online services](guides/online-services.md), [Security](guides/security.md) | `arcade_duo` ("With a friend") |
| A relay | `dream_relay`, a server program of the engine's own (`tools/relay`), and its container, beside Nakama in `tools/online/docker-compose.yml`: rooms with a 5-letter code, messages passed on without being read, since encryption works from player to player through it, and limits on players, rooms, guests, silence and what each sends; tickets that online services sign with HMAC-SHA256 for signed-in players who aren't banned (`request_relay_ticket`), checked by the relay with a shared secret; the runtime's `RelayTransport`, under the simulation and the encryption, with `[network.relay]`, hosting at the address `"relay"` and joining `"relay:<code>"`; lobbies that start on their owner's room (`start_lobby_on_relay`); SHA-256 and HMAC in `core`; `arcade_duo` has "Host online" and joins by code, and falls back to the relay when no server is free; checks play both at 75 ms and 5% loss, and CI through Nakama and the relay's container, with the Nakama module's own tests | ADR [0123](adr/0123-relay.md), [Networking](guides/networking.md#through-a-relay), [Online services](guides/online-services.md#the-relay) | `arcade_duo` ("Host online") |
| Reconnecting ([#125](https://github.com/jarts301/DreamEngine/issues/125)) | The runtime's `ReconnectingTransport`, above the encryption, on by default in `[network.reconnect]`: a session for each player, with a token given over the encrypted connection; peers that keep their numbers; reliable messages numbered and kept until confirmed, so none is lost or repeated across a drop; a drop heard from the transport or from 3 seconds of silence; the player's end connecting again each second and checking the host's identity; Waiting and Back for games, `waiting()` and `seconds_left()` for a countdown, and Disconnected only after 15 seconds; relay rooms that wait 30 seconds for a host that dropped, which takes its room back with the room's key; `Network::interrupt` for checks. `arcade_duo` and `rollback_duel` show a countdown, and checks drop a guest, a host and a guest through the relay for 3 seconds in the middle of a match at 75 ms and 5% loss, and a player in a rollback fight, with both ends still alike; on two Android phones a match went on through trips to the home screen by each, back within a second of resuming | ADR [0128](adr/0128-reconnecting.md), [Networking](guides/networking.md#when-a-player-drops) | `arcade_duo`, `rollback_duel` |
| Game versions ([#126](https://github.com/jarts301/DreamEngine/issues/126)) | `[network] version`, or the game's own: searches find only hosts of the same version; the reconnecting layer's hello carries it, and a host turns away a player of another version with Refused, which `version_problem()` explains, saying which side should update; relay rooms keep their game and version, and say why in `relay_problem()`; `OnlineServices` sends modes as `<mode>@<version>`, so matchmaking, offered servers and lobbies match only one version, and leaves a lobby of another joined by its code; `UpdateRequired` at sign-in for a version older than the services take (`[online_services.local] oldest_version`, Nakama's `DREAM_OLDEST_VERSION`); `core::compare_versions` | ADR [0129](adr/0129-game-versions.md); [Networking](guides/networking.md#game-versions), [Online services](guides/online-services.md#game-versions) | `arcade_duo`'s `versions` check: a guest on 0.9 turned away by a host on 1.0, with the reason, and told to update |
| Running the services, the engine's half ([#127](https://github.com/jarts301/DreamEngine/issues/127)) | `ConnectionGate` under every network: new connections limited per address (an IPv6 network by its first 64 bits), players connecting at once, and connections that take too long, in `[network.connections]`, before any key exchange, and the relay's players admitted once they host or join; `DREAM_SETTINGS_FILES` for secrets given as files, and logs that hide secrets' values; the headless platform's `health_file` and the Dockerfile's `HEALTHCHECK`; relays in several regions, each with a `code_prefix`, handed out by region or by a room's code with tickets (`request_relay_ticket(region, room)`, `Network::use_relay`, Nakama's `DREAM_RELAYS`); `tools/online/production`: Postgres, Nakama behind Caddy's HTTPS, secrets from `make-secrets.sh`, backups and restores, relays and servers for machines in each region, and `check.sh` with alerts to a webhook | ADR [0130](adr/0130-running-the-services.md); [Hosting](guides/hosting.md), [Networking](guides/networking.md#limits-on-new-connections), [Online services](guides/online-services.md#relays-in-several-regions) | `arcade_duo` hosts in `duo.relay_region` and uses the relay a ticket names; CI hands out its relay, whose codes start with C |
| Ranked play, the online services' half ([#129](https://github.com/jarts301/DreamEngine/issues/129)) | `online_services` gains ranked play: modes the services rank (`DREAM_RANKED_MODES`, `ranked_modes`), whose players matchmaking pairs by Glicko-2 rating within a gap that widens as they wait, only on dedicated servers; `report_result`, which a server sends with the HTTP key and the services take only for a match they made on it for exactly those players, once, answering each player's rating before and after; `request_rematch` for the same players on the same server; each player's last 20 matches and a mode's leaderboard, at the top or around a player; the ratings in `online_services/ratings.h`, in the Nakama module in Lua, and in `test_module.py`, checked against Glickman's worked example | ADR [0131](adr/0131-ranked-play.md), [Online services](guides/online-services.md#ranked-play) | `arcade_duo` ("Play ranked") |
| Ranked play in `arcade_duo` ([#129](https://github.com/jarts301/DreamEngine/issues/129)) | `duo_ranked`, played on servers of its own (`[duo] mode`, `server-ranked` in `tools/online`); matches that end after `[duo] match_seconds` or once every crate is down, after which throws, hits and Restart don't count; the server reports both scores by the accounts it verified, and a player who leaves a running match loses; a results screen with who won and each rating before and after; rematches on the same server once both players ask; "Standings" with the player's last ten ranked matches and the leaderboard, at the top or around them; a check that plays two rated matches with a rematch between, and CI the same through Nakama | ADR [0132](adr/0132-arcade-duo-ranked.md), [Online services](guides/online-services.md#in-arcade_duo) | `arcade_duo` |
| Lobbies and friends as they change ([#131](https://github.com/jarts301/DreamEngine/issues/131)) | WebSockets in `system_http` with each system's own client: WinHTTP's, NSURLSession's, and the library's own framing (RFC 6455) over a connection the system's libcurl or Java's sockets open, with their TLS; `Platform::open_websocket` in `sdl3` and `headless`; the Nakama module's notifications, a lobby's state to its members as it changes and a word to players whose friends changed or who were asked or invited; the `nakama` backend keeping the socket open on a thread of its own once a player signs in, pinging it, opening it again after a drop, asking for the lobby every 5 seconds rather than each second while it is open, and polling as before when it can't be; `realtime()`. CI meets in a lobby through Nakama with polling every 10 seconds, in under 8 seconds | ADR [0133](adr/0133-realtime-socket.md), [Online services](guides/online-services.md#changes-as-they-happen) | `arcade_duo` ("With a friend") |
| Seeing only what a player may ([#132](https://github.com/jarts301/DreamEngine/issues/132)) | `Relevance` on a replicated entity: every guest, guests near it, looked up on a grid of `near_distance` cells around what they own or `set_viewpoint` gives, its owner, a team that `set_team` puts guests on, or the game's `is_relevant`, with `in_sight` for line of sight over the physics' rays; `[replication] relevance` for entities without one; `net_replication`'s `host_write_filtered_state`, with `snapshot` keeping each guest's own views, so what a guest may not see is never in its messages, is removed from its world, and comes back whole when it may; `bytes_per_second`, spent on a guest's own, then by priority, more for nearer entities, with those that waited going first. Checked by tests that look for a hidden entity's bytes in every message, and by `arcade_duo`'s `secrets` check, where each seat's mark reaches only its own player | ADR [0135](adr/0135-relevance.md), [Networking](guides/networking.md#sending-each-player-only-what-they-may-see) | `arcade_duo` |
| Players connected directly ([#130](https://github.com/jarts301/DreamEngine/issues/130)) | The relay's version 4 tells a host and its guest the address and port it sees each other at, with a token for the pair, when both allow it (`[network.relay] direct`, on by default); a host through the relay also hosts on the socket it reaches the relay from, and punches toward its guest with the transport's new `punch()`, while the guest connects to it from its own relay socket with the token, which `enet` carries in its connect data; within `punch_seconds` (3) they play directly as the same peers and the guest leaves the room, or else through the relay, which the guest tells the host; a host takes a direct connection only with a waiting guest's token; direct guests stay when the host loses the relay; `Network::direct()`; relays still take version-3 games. Checked over an internet in memory with routers of both kinds, strangers, drops and old players, and by `arcade_duo`'s `relay_direct` check on 127.0.0.1 | ADR [0134](adr/0134-direct-connections.md), [Networking](guides/networking.md#playing-directly) | `arcade_duo` |
| Online play on Apple platforms ([#123](https://github.com/jarts301/DreamEngine/issues/123)) | Hosts and players over IPv6; the local network's use declared, and searches that say why an iPhone can't find hosts; the online checks run on a Mac and on an iPhone. On 2026-12-21 an iPhone 11 and a Mac each played an Android phone and a PC, through a dedicated server and through the relay, at 150 ms and 5% loss simulated on one home network: all eight matches stayed in sync. iPhones search for hosts only with Apple's multicast entitlement, and join by address, a server or the relay without it | ADRs [0124](adr/0124-apple-checks-on-a-mac.md), [0125](adr/0125-ipv6.md) and [0126](adr/0126-local-network-on-apple-devices.md) | `arcade_duo` |
| Data for each player | `online_services` keeps what a game saves for each player: entries of text that the player's game changes, such as a deck, and entries that only a dedicated server gives, such as coins; saved over the copy last seen or not at all, several together, also of several players; direct writes to the engine's collections refused by the Nakama module | ADR [0150](adr/0150-player-data.md), [Online services](guides/online-services.md#data-for-each-player) | `arcade_duo` (coins in "Standings") |
| Thousands of players online | The Nakama module gives each player, lobby, server and search a storage object of its own, changed together or not at all, where two objects held everyone and broke down at about 200 online; the first start carries players over | ADR [0151](adr/0151-a-record-for-each-player.md), [Hosting](guides/hosting.md#updating) | |
| Getting a player back on another device | `online_services` finds the same player again by a recovery code or a linked store account, never merges two, and deletes a player with all their data; the new `player_account` interface asks a store who the player is, with `local` for tests and `null`; Nakama keeps only a code's hash | ADR [0152](adr/0152-player-accounts.md), [Online services](guides/online-services.md#getting-a-player-back-on-another-device) | `arcade_duo` ("Standings") |

**Missing, in the order planned**

| # | Area | What is missing | Builds or waits on |
|---|---|---|---|
| 5 | Steam, and physics in rollback | `steam_networking` as a game module; physics whose worlds save and load and play alike everywhere (Jolt's state recorder and its cross-platform determinism), behind a setting, for games that roll back; spectators | A Steamworks account; ADR [0083](adr/0083-proprietary-sdks-in-game-modules.md); rollback (done) |
| 9 | Store accounts ([#128](https://github.com/jarts301/DreamEngine/issues/128)) | Store accounts as game modules of `player_account` (Steam, Epic, Google Play, Game Center) | Accounts, lobbies and linking accounts (done); the stores' accounts |
| 13 | Running the services, the other half ([#127](https://github.com/jarts301/DreamEngine/issues/127)) | A copy of `tools/online/production` set up from nothing with a cloud provider, following [Hosting](guides/hosting.md), with `arcade_duo` played through it from phones on mobile data, one of them connecting directly to the other through its relay; servers started and stopped as players need them | The engine's half (done); an account with a cloud provider |

**Notes**

Online play splits into interfaces, so each part can be replaced:

| Interface | Job | Backends |
|---|---|---|
| `net_transport` | Moving packets: reliable and unreliable channels, connections; encrypted by the runtime with a `net_crypto` backend, `sodium` (ISC) or `null` | Done: `enet` (MIT), `loopback` and `null`. Planned: `gns` (Valve's GameNetworkingSockets, BSD-3), `websocket` for browsers and restrictive networks; as game modules: `steam_networking` |
| `net_replication` | Keeping the world in sync | Done: `snapshot` (server-authoritative state with interpolation and client prediction) and `null` |
| `net_rollback` | Keeping deterministic games alike from inputs alone, for fighting and action games | Done: `inputs` and `null` |
| `anti_cheat` | Deciding what to do about a player's reports: warnings, disconnects and bans | Done: `server` (a score from weighted reports) and `null` |
| `online_services` | Accounts, friends, presence, lobbies, matchmaking, bans, leaderboards | Done: `nakama` (Apache 2.0, self-hostable: sign-in, names, friends, lobbies, bans and matchmaking onto servers), `local` for tests, `null` |
| `player_account` | Proving which store account a player has, to link it to their player | Done: `local` for tests, `null`. Planned as game modules: `steam`, `epic`, `google_play`, `game_center` |
| `voice_chat` (later) | Voice between players | `opus` (BSD), `null` |

Decided when the phase started:

- In step 1 one player hosts, and the host's code is what runs on a dedicated server in step 3.
- Testing under a bad network came first, in step 1, as a wrapper around any transport, so every
  later step is tested at the pass condition's latency and loss from the start.
- Nothing leaves the local network unencrypted: the encrypted transport comes before online
  services, in step 4.
- Rollback is an interface of its own, `net_rollback`, rather than a backend of `net_replication`:
  it has no host world, and every program is equal (ADR [0120](adr/0120-rollback.md)).
- The engine checks what is the same in every game, sizes, rates and timing, and each game what its
  inputs may do; deciding whom to disconnect is an interface, `anti_cheat`, so it can be tuned or
  replaced (ADR [0121](adr/0121-security.md)).

**Pass condition:** an Android phone, an iPhone, a Mac and a PC play the same match through a
dedicated server and through the relay, at 150 ms of simulated latency and 5% packet loss, and the
match stays in sync. Met on 2026-12-21 with `arcade_duo`, a game for two, so in pairs: an iPhone and
a Mac each against an Android phone and a PC.

### Phase 17: more platforms

**State:** Not started.

**Goal:** the same games on the platforms left.

**Done:** nothing yet.

**Missing, in the order planned**

| # | Area | What is missing | Builds or waits on |
|---|---|---|---|
| 1 | Consoles | Xbox, PlayStation and Switch as game modules, in private folders under each vendor's developer agreement: platform, graphics API, store services. The interfaces built earlier are the points they plug into | ADR [0083](adr/0083-proprietary-sdks-in-game-modules.md); the vendors' agreements |
| 2 | Web | Emscripten, with `rhi: webgpu` and `net_transport: websocket`, as an option for demos | Phase 16, for `net_transport` |
| 3 | Android TV, Chromebooks and foldables | Support for each, once resizable windows are in | Gamepads and menus driven by them, which are done (ADR [0035](adr/0035-gamepads.md), [0073](adr/0073-menu-focus-navigation.md)) |

**Pass condition:** none yet; the phase gets one when it starts.

### Phase 18: third-person games in rich places

**State:** In progress. Steps 1 to 6 are done. Step 7, new graphics cards, has four parts of five:
shadows by rays, reflections and light by rays, upscaling that adds up frames, and frame generation.
The fifth brings what only Vulkan has to Direct3D.

**Goal:** single-player games seen from behind a character, in detailed places joined by doors and
corridors, on PC first, then Macs and consoles. They run on graphics cards of 2016 with 4 GB of
memory, and use what new ones have.

**Done**

| Area | What works | Decisions and guide | Samples |
|---|---|---|---|
| Characters and levels | `physics3d` with mesh and convex shapes from models, layers, rays that leave bodies out, shapes cast through the level, and characters that climb stairs and slopes, ride lifts, crouch and push, all in `jolt`; `Character3D` in the runtime and `character` in scenes | ADR [0158](adr/0158-characters-and-level-collision.md), [Characters and cameras](guides/characters.md) | `third_person` |
| Mouse look | `App::set_mouse_captured` and `InputActions::mouse_moved` | ADR [0159](adr/0159-mouse-capture.md), [Input](guides/input.md) | `third_person` |
| Cameras | `camera_rig` with `third_person`, over the shoulder or turning around the character, with a smooth change between them, aiming, locking on and staying out of walls, and `null`; `FollowCamera` in the runtime | ADR [0160](adr/0160-camera-rigs.md), [Characters and cameras](guides/characters.md) | `third_person` |
| Blended animation | `animation_graph` with `graph`: clips blended by speed and direction, states with changes between them, and layers that move only some joints, from a file; joint weights in `animation`; `AnimatorGraph` and `AttachedToJoint` in the runtime | ADR [0161](adr/0161-animation-graphs.md), [Animation](guides/animation.md#animation-graphs) | `combat` |
| Weapon hits | `hit_detection` with `sweep`: weapons swept through each frame against the parts of others; `Hits` in the runtime, which walls stop | ADR [0162](adr/0162-hit-detection.md), [Fighting](guides/fighting.md) | `combat` |
| A renderer for PC, its first part | `forward_hd`: a first pass that leaves depth, normals and motion, ambient occlusion, and temporal anti-aliasing that follows what moves, on every graphics API, each part of the player's graphics quality | ADR [0163](adr/0163-forward-hd-renderer.md), [Graphics for PCs](guides/pc-graphics.md) | `graphics_hd` |
| A renderer for PC, its second part | In `forward_hd`: fog that lights shine into, with their shadows; decals with normals and roughness; pictures that spot lights shine through; color grading by settings and tables; `Decal` and `ColorGrading` in the runtime, and images of numbers | ADR [0164](adr/0164-light-in-fog.md), [0165](adr/0165-decals-and-light-patterns.md), [0166](adr/0166-color-grading.md), [Graphics for PCs](guides/pc-graphics.md) | `graphics_hd` |
| A renderer for PC, its third part | `upscaler` with `fsr`, AMD's FSR 1, on every graphics API, and `null`; pipelines kept between runs, with Vulkan and Direct3D 12; what the graphics card and the renderer can do, for games to ask | ADR [0167](adr/0167-upscaling.md), [0168](adr/0168-pipeline-cache.md), [0169](adr/0169-what-the-graphics-card-can-do.md), [Graphics for PCs](guides/pc-graphics.md#upscaling) | `graphics_hd` |
| Levels that load around the player | Assets and scenes loaded on threads, a set time of each frame for the rest, and uploads that don't wait for the graphics card; `level_streaming` with `areas` and `null`; `Level` in the runtime, with bundles | ADR [0170](adr/0170-loading-in-the-background.md), [0171](adr/0171-level-streaming.md), [Levels](guides/levels.md) | `places` |
| Rooms out of sight | `visibility` with `portals`, which looks through a level's openings, and `null`; `Sight` in the runtime, and parts drawn only for their shadows in the renderers | ADR [0172](adr/0172-visibility.md), [Levels](guides/levels.md#not-drawing-what-is-behind-walls) | `places` |
| Places that remember | `world_state` with `saved`, for areas that come back and for saves, and `null`; `WorldMemory` in the runtime and `remembered` in scenes | ADR [0173](adr/0173-world-state.md), [Levels](guides/levels.md#rooms-that-remember) | `places` |
| Things to use | `interaction` with `nearest` and `null`; `Interactions` in the runtime and `interactable` in scenes | ADR [0174](adr/0174-interaction.md), [Levels](guides/levels.md#things-to-use) | `places` |
| Filling places | Prefabs, groups of entities that scenes copy, with changes for one copy; handles, snapping, copying and prefabs in the editor | ADR [0175](adr/0175-prefabs.md), [0176](adr/0176-editor-tools.md), [The editor](guides/editor.md) | `places` |
| Enemies | `navigation` with `recast`, for ways worked out on a thread as areas come and go; `perception` with `senses`, for sight, hearing and memory; `behavior` with `tree`, for behavior trees in files; and `null` for each. `Navigation`, `Perception` and `Behaviors` in the runtime, and `navigator`, `navigation_blocker`, `watcher`, `noticeable` and `behavior` in scenes | ADR [0177](adr/0177-navigation.md), [0178](adr/0178-perception.md), [0179](adr/0179-behavior.md), [Enemies](guides/enemies.md) | `enemies` |
| Sound | Groups, muffling, echo and starting on the same sample in `audio`, with `miniaudio`; `acoustics` with `rooms`, for sound through doors and walls; `music` with `layers`, for scores that follow the game; and `null` for each. `Acoustics` and `Music` in the runtime, and `sound_room` and `sound_opening` in scenes | ADR [0180](adr/0180-sound-groups-effects-and-echo.md), [0181](adr/0181-acoustics.md), [0182](adr/0182-layered-music.md), [Sound](guides/sound.md) | `acoustics` |
| Bodies that fit the ground | `inverse_kinematics` with `analytic`, for feet on stairs and slopes and heads that look at things; `ragdoll` with `jointed`, for bodies that fall limp and get up; `null` for each; and a swing-twist joint in `physics3d`, with `jolt`. `InverseKinematics` and `Ragdolls` in the runtime, and `legs`, `look_at` and `ragdoll` in scenes | ADR [0183](adr/0183-inverse-kinematics.md), [0184](adr/0184-ragdolls.md), [Bodies that fit the ground](guides/bodies.md) | `bodies` |
| Skies and drifting fog | `sky` with `atmosphere` and `null`, `Skies` in the runtime and a `sky` in scenes: the sky, its light and the sun's color from where the sun is, made by a few threads beside the game. In `forward_hd`, fog that gathers in patches and drifts, and `fog_patch` for fog in one place | ADR [0185](adr/0185-skies.md), [0186](adr/0186-fog-in-patches.md), [Skies](guides/sky.md), [Fog](guides/fog.md) | `skies` |
| Light for rooms | `light_baker` with `path_traced` and `null`: light that goes from wall to wall, worked out while a level is made, as points in a grid and a picture for reflections. `LightBaking` in the runtime, `baked_light` in scenes and "Bake light" in the editor. In `forward_hd`, that light, and reflections of what is on the screen | ADR [0187](adr/0187-baked-light.md), [0188](adr/0188-reflections-from-the-screen.md), [Light for rooms](guides/baked-light.md) | `rooms` |
| Plants and water | `vegetation` with `instanced`, for thousands of plants on the ground by a few settings; `water` with `waves`, for lakes and flooded rooms; and `null` for each. `Vegetation` and `Waters` in the runtime, and `plants`, `water` and `floats` in scenes. In `forward_hd`, crowds that the graphics card chooses from by itself, with indirect draws in every graphics API, and water that shows its bottom and mirrors its shores | ADR [0190](adr/0190-indirect-draws.md), [0191](adr/0191-crowds.md), [0192](adr/0192-vegetation.md), [0193](adr/0193-water.md), [Nature](guides/nature.md) | `nature` |
| Mesh shaders | `mesh_clusterer` with `meshoptimizer` and `null`: detailed models in clusters, of which `forward_hd` leaves out those out of view or facing away, with `vulkan` on cards that have mesh shaders. Others draw as before | ADR [0194](adr/0194-mesh-shaders.md), [Graphics for PCs](guides/pc-graphics.md#very-detailed-models) | `nature` |
| Textures by level of detail | `texture_streaming` with `mips` and `null`: models' textures in memory only as sharp as the view needs, within a budget; read and decoded beside the game, a part of the file at a time | ADR [0195](adr/0195-texture-streaming.md), [Texture streaming](guides/texture-streaming.md) | `texture_streaming` |
| Conversations | `dialogue` with `ink`, for stories written in inkle's Ink and compiled by the build, and `null`; `Conversation` in the runtime, with who speaks, translations and saves | ADR [0196](adr/0196-dialogue.md), [Conversations](guides/dialogue.md) | `dialogue` |
| Cinematics | `cinematics` with `timeline`, for scenes that play by themselves from a file, and `null`; `Cinematics` in the runtime, which borrows the camera and moves people, lights, sounds and conversations; `set_opacity` in `ui`, with `rmlui` | ADR [0197](adr/0197-cinematics.md), [Cinematics](guides/cinematics.md) | `cinematics` |
| Faces, hair and cloth | `shape_keys` with `sparse`, for expressions from models' shape keys, and `spring_bones` with `damped`, for joints that swing; `null` for each; `update_buffer` in `rhi`, for vertices that change. `Faces` and `SwingingJoints` in the runtime, `face` and `swinging` in scenes, and `[faces]` in cinematics | ADR [0198](adr/0198-shape-keys.md), [0199](adr/0199-swinging-joints.md), [Faces](guides/faces.md) | `faces` |
| Shadows by rays | `ray_scene` with `hardware` and `null`, for graphics cards that trace rays, with `vulkan`: `forward_hd` finds the shadows of the sun and two lamps with them, sharp where they start and softer farther on. Others draw shadow maps as before | ADR [0200](adr/0200-ray-scenes.md), [0201](adr/0201-shadows-by-rays.md), [Graphics for PCs](guides/pc-graphics.md#ray-tracing) | `ray_tracing` |
| Reflections and light by rays | On the same cards, `forward_hd` has smooth surfaces mirror also what the camera doesn't see, and light go on from surface to surface as it changes, with characters, faces and cut-out parts in the ray scene | ADR [0202](adr/0202-reflections-and-light-by-rays.md), [Graphics for PCs](guides/pc-graphics.md#ray-tracing) | `ray_tracing` |
| Upscaling that adds up frames | With the upscaler `temporal`, `forward_hd` draws the scene at two thirds or half of the window's size, and gets most of the detail back from the frames before, on any graphics card | ADR [0203](adr/0203-upscaling-over-frames.md), [Graphics for PCs](guides/pc-graphics.md#upscaling) | `graphics_hd`, `ray_tracing` |
| Pictures between frames | `frame_generation` with `midway` and `null`: `forward_hd` shows a picture halfway between each two frames, made from how everything moved, half a frame before the second of them. With `vulkan`, whose frames may have two pictures, on cards that can show one while they draw the next | ADR [0204](adr/0204-frame-generation.md), [Graphics for PCs](guides/pc-graphics.md#frame-generation) | `graphics_hd` |

**Missing, in the order planned**

| # | Area | What is missing | Builds or waits on |
|---|---|---|---|
| 5 | Light and nature | Done: skies, drifting fog, light for rooms, plants, water, mesh shaders and textures by level of detail | Step 2 |
| 6 | Telling a story | Done: conversations, cinematics, faces, and hair and cloth | Step 1 |
| 7 | New graphics cards | Done, with Vulkan: shadows, reflections and light between surfaces by rays, with characters in them, mesh shaders, and frame generation; and on any card upscaling that adds up frames. Missing: [the same with Direct3D](#what-direct3d-lacks). NVIDIA's DLSS as `upscaler` and `frame_generation` modules in games, as its SDK is proprietary | Step 2; ADR [0083](adr/0083-proprietary-sdks-in-game-modules.md) |
| 8 | Camera and image effects | In two parts, and each effect can be turned off. First, the camera's: exposure that follows the light, as eyes do, depth of field, blur of what moves, film grain, dark corners, color fringes and lens distortion, which a game can raise with fear or low health. Then contact shadows without rays, in the small gaps that shadow maps miss, and light that shines through skin | Step 2's first pass over the scene |
| 9 | PC and Mac releases | Tried on old and new PCs, and a Mac | Phase 15's stores and signing |
| 10 | Consoles | One at a time, as private modules | Each maker's approval and hardware (Phase 17) |

#### What Direct3D lacks

Most of `forward_hd` already works the same with every graphics API: ambient occlusion, light in fog,
decals, grading, both upscalers, crowds of plants, water and texture streaming. Three things work only
with Vulkan:

| What | `directx12` | `directx`, Direct3D 11 |
|---|---|---|
| Shadows, reflections and light by rays (ADR [0200](adr/0200-ray-scenes.md)) | To add: `rhi`'s ray scenes, on cards with ray tracing tier 1.1 | Can't: Direct3D 11 has no ray tracing. Shadow maps, as now |
| Mesh shaders for detailed models (ADR [0194](adr/0194-mesh-shaders.md)) | To add: `rhi`'s mesh draws, on cards with mesh shaders | Can't: it has no mesh shaders. Models are drawn whole, as now |
| Pictures between frames (ADR [0204](adr/0204-frame-generation.md)) | To add: frames of two pictures, with a queue that shows them | To try: it has one queue, so a picture may have to wait for the next frame's drawing. Kept only if the pictures come out evenly |

The first two need shaders of model 6.5, and so Microsoft's newer shader compiler in the build, beside
the one for model 5 that all Direct3D shaders use now. Games that don't ask for them keep the old one.
The checks compare the pictures with those of Vulkan.

**Notes**

- Each feature is a module, with `null`, so games that list none of them stay as they are. Phones
  keep `forward` and `forward_plus`.
- **Deferred rendering is left out on purpose.** It draws many lights faster, not better: the picture is
  the same. `forward_hd` takes 256 lights, and already has a first pass with depth, normals and motion,
  from which its effects work. Deferred rendering would need a second way to light games' material
  shaders and what is blended, and more memory traffic for each pixel, which cards of 2016 have little
  room for (ADR [0163](adr/0163-forward-hd-renderer.md)). It is worth another look if a real level turns
  out slow because of its lights or of surfaces drawn behind others.
- The engine becomes 1.0 after step 9 ([Versions](release-plan.md#2-versions)).
- A feature that a card lacks is left out of the settings and skipped, and the game plays without it.
- Models, animations, textures, music and sounds come from people
  (ADR [0137](adr/0137-human-made-art.md)). The samples use plain shapes until they have some.

**Pass condition:** a character fights and explores through several connected areas without a loading
screen, at 30 frames a second on a card of 2016 with 4 GB, and with ray tracing and frame generation
on a new one.

### Samples by phase

Every sample, under the phase whose features it was made to show or, for those made later, the
phase it was made in, with what else it shows and that feature's phase in brackets.
[samples/README.md](../samples/README.md) describes what each one draws.

| Phase | Sample | Features it shows | Also shows |
|---|---|---|---|
| 3 | [hello_game](../samples/hello_game) | Window, lifecycle, files and input actions | Profiling and crash reports (11); a game's own module (15) |
| 4 | [cube](../samples/cube) | The graphics interface and Slang shaders alone | Screenshot tests (11) |
| 5 | [scene_demo](../samples/scene_demo) | Scenes, components, shared assets and events | Asset bundles (13) |
| 6 | [render_demo](../samples/render_demo) | The renderer, models and textures | Rendering features together, in one yard (12) |
| 7 | [physics_demo](../samples/physics_demo) | 3D and 2D physics, sensors, joints and debug shapes | `impulse` and Chipmunk (10) |
| 8 | [arcade_demo](../samples/arcade_demo) | Audio, a HUD and menu, and debug tools, in a small game | Second backends (10); profiling, a memory budget and a crash (11) |
| 9 | [toppler](../samples/toppler) | A complete game | Second backends (10); the aiming cursor (12); iPhones and Metal (14) |
| 12 | [render_targets](../samples/render_targets) | Render targets | |
| 12 | [shadows](../samples/shadows) | Cascaded shadows from the sun | |
| 12 | [forest](../samples/forest) | Culling, instancing and levels of detail | |
| 12 | [materials](../samples/materials) | PBR materials, normal maps and transparency | Cooked textures (11, 13) |
| 12 | [material_shaders](../samples/material_shaders) | Games' own shaders for materials: leaves in the scene's wind, dissolving, rim light and water | Instancing and skinning with them |
| 12 | [lights](../samples/lights) | Point and spot lights and their shadows | |
| 12 | [environment](../samples/environment) | HDR environments and bloom | |
| 12 | [fog](../samples/fog) | Fog over models, water, glass, particles, trails and the sky: mist, haze, a low sun and none | |
| 12 | [particles](../samples/particles) | Particles, curves, flipbooks, effect files, trails and soft particles | |
| 12 | [gpu_particles](../samples/gpu_particles) | Particles and trails moved by compute shaders | |
| 12 | [platformer](../samples/platformer) | Sprites, tile maps, parallax, 9-slice sprites and atlases | 2D physics (7) |
| 12 | [top_down](../samples/top_down) | Tiled maps, sorting by height and the renderer for 2D alone | |
| 12 | [compute](../samples/compute) | Compute shaders and storage buffers | |
| 12 | [animation](../samples/animation) | Skeletal animation and fades between clips | |
| 12 | [characters](../samples/characters) | Root motion, animation events and crowds | |
| 12 | [input](../samples/input) | Gamepads, analog values and actions | A phone that vibrates, without the system's bars (15) |
| 12 | [physics](../samples/physics) | 3D physics (7), as a feature sample | |
| 12 | [ui](../samples/ui) | Menus and a HUD (8), stepped through with a gamepad, and rebinding; panels with shadows; crates that spin under a finger | Translated documents (15) |
| 13 | [template](../samples/template) | The project `dream new` makes | |
| 15 | [stores](../samples/stores) | Achievements, billing, leaderboards, cloud saves, presence and ads | |
| 15 | [privacy](../samples/privacy) | The player's consent, analytics, and ads that follow it | |
| 15 | [saves](../samples/saves) | Saves with checksums, upgraded from old formats and copied to the cloud | |
| 15 | [localization](../samples/localization) | Text in English, Spanish and Polish, with plural forms | |
| 15 | [display](../samples/display) | Display modes and vsync | |
| 15 | [settings_menu](../samples/settings_menu) | The engine's settings menu | |
| 15 | [accessibility](../samples/accessibility) | Text size and subtitles | |
| 15 | [color_vision](../samples/color_vision) | Filters for color-blind players | |
| 15 | [text_fields](../samples/text_fields) | Text fields with the system's keyboard or the engine's | |
| 15 | [quality](../samples/quality) | Quality presets, the choice made for the GPU, and a frame limit | Lights, shadows and bloom (12) |
| 16 | [arcade_duo](../samples/arcade_duo) | Two players on one network, their worlds kept in sync, and a simulated worse network | The arcade's physics, sounds and screens (8) |
| 18 | [third_person](../samples/third_person) | Characters, level collision, mouse look and the cameras that follow | Physics (7) and gamepads (12) |
| 18 | [places](../samples/places) | Rooms that load and unload behind doors while the game runs, aren't drawn while out of sight, and stay as they were left | Bundles (13), characters and cameras (18) |
| 18 | [combat](../samples/combat) | Animation graphs with a layer for the arms, a sword held by a joint, and what it hits | Characters and cameras (18) |
| 18 | [enemies](../samples/enemies) | Guards who walk around walls, see, hear, chase, search and give up | Animation graphs and characters (18) |
| 18 | [dialogue](../samples/dialogue) | A conversation with choices, in two languages, that lights a lamp | The UI (5) and localization (15) |
| 18 | [cinematics](../samples/cinematics) | Two people who meet, with shots, moves, lines, a light and a sound on a timeline | Conversations (18) |
| 18 | [faces](../samples/faces) | A ball that takes shapes as a face does and blinks, and a tentacle that swings as hair would | Animation (12) |
| 18 | [ray_tracing](../samples/ray_tracing) | Shadows by rays, sharp where they start and softer farther on, a room lit by what its walls throw back, balls that mirror it, and keys that turn each off | Ray scenes (18) |
| 18 | [skies](../samples/skies) | A sky that follows the sun from day to night, and mist in drifting patches | Light in fog (18) |
| 18 | [rooms](../samples/rooms) | Two rooms with baked light, a ball that mirrors its room, and a floor that mirrors the screen | Skies, decals and color grading (18) |
| 18 | [nature](../samples/nature) | Thousands of plants on hills, and a lake with waves that a raft floats on | Skies (18), wind and material shaders (12) |
| 18 | [bodies](../samples/bodies) | Feet on stairs and slopes, heads that follow a ball, and people who fall limp and get up | Animation graphs and characters (18) |
| 18 | [acoustics](../samples/acoustics) | A radio behind a door, a hall that echoes, and music that follows the game | Animation graphs and characters (18) |
| 18 | [graphics_hd](../samples/graphics_hd) | Ambient occlusion, temporal anti-aliasing, light in fog, decals, a lamp that shines through a picture, color grading and upscaling, each with a key that turns it off | Environment lighting and animation (12) |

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
   Phases wait on things outside the code, such as Apple's paid account and the stores' SDKs, so
   online play started while Phases 14 and 15 wait, and third-person games (Phase 18) while what is
   left of online play waits on accounts too.
6. **License:** decided: the MIT License, with no contributor agreement
   ([ADR 0112](adr/0112-back-to-mit.md)). The Apache License 2.0 with a CLA was tried for
   0.3.0-beta.2 and dropped ([ADR 0111](adr/0111-apache-license-and-a-cla.md)). Paid add-ons, if
   any, are separate code.

## 6. Summary

The engine can already ship small, polished 3D and 2D games on Windows and Android phones, and runs
them on Macs and iPhones, built from modules that swap through configuration, and with the testing,
profiling and crash tooling, crash uploads included, that professional work needs. Before a
commercial release on Steam, Google Play or the App Store, it most needs:
- the first store modules, in a game, over the interfaces that exist (Phase 15);
- code signing on Windows, depots on Steam and App Store uploads; signed Android releases exist
  (Phase 15);
- notarization and TestFlight, which wait on a paid Apple developer account (Phase 14);
- an asset browser in the editor (Phase 13).

Online, games already play on one local network or on dedicated servers that matchmaking hands
out, with their worlds kept in sync and their traffic encrypted, fights stay alike to the frame
by rollback, hosts check what players send and disconnect and ban cheaters, players have names,
friends and lobbies to play together, and a relay lets players host for each other over the
internet, a player who drops comes back to the same match, players meet only players of
their own game version, and each is sent only what they may see. Matches between Macs, iPhones,
Android phones and PCs stay in sync. Before a versus game ships on every platform it still needs
services run for real players
(Phase 16, [#133](https://github.com/jarts301/DreamEngine/issues/133)); physics in rollback and Steam networking come later.

Third-person games in rich 3D places have their first step: characters that walk through a level,
cameras that follow them, blended animation and weapons that hit. A renderer for PC graphics cards
has ambient occlusion, temporal anti-aliasing, light in fog, decals, color grading and upscaling, and
a level's areas load around the player without a loading screen and remember what happened in them.
The editor fills such places with handles and prefabs, and enemies find their way through them, see, hear
and decide what to do. Sound comes through doors and echoes as the room does, and music follows the
game. Feet stand on stairs and slopes, heads look at things, and bodies fall limp. Skies
follow the sun, and mist drifts under them. Light goes on
from wall to wall in rooms, plants cover the ground, and lakes have waves that things float on. Very detailed models
are drawn with mesh shaders on cards that have them, textures are only as sharp as the view needs, and cards that trace rays find shadows, reflections and the light between surfaces with them (Phase 18). The engine becomes 1.0 once such a game can be released on PC and Mac.

What a game would want to swap in each of those is planned as a module, as is everything for online
play, so a project only carries what it uses.
