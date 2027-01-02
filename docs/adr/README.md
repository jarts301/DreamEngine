# Architecture decision records

Each file records one decision that shapes the engine: what was decided, why, and what it costs.
Changing a decision means adding a new record that supersedes the old one, not rewriting history.

| ADR | Decision |
|---|---|
| [0001](0001-layered-architecture.md) | Layers, dependency direction and module rules |
| [0002](0002-cpp-subset.md) | The C++20 subset the engine uses |
| [0003](0003-naming-and-layout.md) | Naming and repository layout |
| [0004](0004-initial-targets.md) | First targets: 3D, SDL3 backend, Android API 29 |
| [0005](0005-core-design-choices.md) | Math conventions, configuration format, job system |
| [0006](0006-module-system.md) | Module selection, registration and the layer check |
| [0007](0007-platform-and-game-loop.md) | Platform layer, lifecycle, game loop and APK packaging |
| [0008](0008-rhi-and-shaders.md) | Graphics interface, Vulkan baseline and shader pipeline |
| [0009](0009-world-assets-scenes.md) | Entities, events, assets and scene files |
| [0010](0010-renderer-v1.md) | Forward renderer, models and textures |
| [0011](0011-physics.md) | 3D and 2D physics, fixed timestep and debug drawing |
| [0012](0012-audio-and-ui.md) | Audio, game and debug interfaces drawn by the renderer |
| [0013](0013-directx-and-shader-formats.md) | DirectX backend, shader formats per backend and shader bindings |
| [0014](0014-more-backends-and-libraries.md) | Second physics, audio and interface backends, and in-house libraries |
| [0015](0015-profiling.md) | Profiling zones in Core, a swappable profiler and Chrome trace files |
| [0016](0016-profiling-resources.md) | Frame timing, memory, CPU and engine counters in profiles |
| [0017](0017-gpu-frame-time.md) | GPU frame time, measured with timestamps on DirectX and Vulkan |
| [0018](0018-memory-budgets.md) | Memory budgets, pressure levels and an emergency reserve against running out of memory |
| [0019](0019-crash-reports.md) | Crash reports and minidumps, written without allocating, and simulated crashes |
| [0020](0020-first-game.md) | Toppler, the first game, and what it changed in the engine |
| [0021](0021-screenshot-tests.md) | Screenshot tests: frame capture in the graphics backends, compared with reference images |
| [0022](0022-licenses-and-frozen-libraries.md) | Wider third-party licenses, frozen in-house libraries, and Windows and Android as the targets |
| [0023](0023-direct3d-12.md) | A Direct3D 12 backend beside Direct3D 11, loading the same shaders |
| [0024](0024-texture-cooking.md) | Textures cooked to KTX2 and transcoded to BC7 or ASTC, and PC games packaged with an asset archive |
| [0025](0025-hot-reload.md) | Hot reloading shaders and assets while a game runs |
| [0026](0026-opengl.md) | OpenGL and OpenGL ES backends, with shaders compiled through SPIRV-Cross |
| [0027](0027-render-targets.md) | Render targets, three texture slots with a shadow comparison, and depth-only pipelines |
| [0028](0028-hdr-and-tone-mapping.md) | The renderer's HDR scene, its format per device, and Khronos PBR Neutral tone mapping |
| [0029](0029-directional-shadows.md) | Shadows from the directional light, on by default per device |
| [0030](0030-renderer-module.md) | The renderer is a module, chosen in `dream.toml` |
| [0031](0031-frustum-culling.md) | Parts out of the camera's view, or out of a shadow cascade, are skipped |
| [0032](0032-instancing-and-lods.md) | Repeated parts are drawn as instances, and distant ones with simpler versions |
| [0033](0033-pbr-materials-and-normal-maps.md) | Materials are glTF's metallic-roughness PBR, with normal maps and tangents from a module |
| [0034](0034-transparency.md) | Blended, cut-out and double-sided materials, drawn in passes after opaque ones |
| [0035](0035-gamepads.md) | Gamepads through an `input_device` module, bound to the same actions as keys, with analog values |
| [0036](0036-skeletal-animation.md) | Skeletal animation through an `animation` module (ozz-animation), with GPU skinning |
| [0037](0037-point-and-spot-lights.md) | Point and spot lights, sorted into clusters on the CPU, in `forward` and `forward_plus` |
| [0038](0038-particles.md) | Particles: a `particles` interface simulated on the CPU, drawn as camera-facing squares |
| [0039](0039-sprites-and-tile-maps.md) | 2D sprites, sprite-sheet animation and tile maps, drawn by the renderer modules over the scene |
| [0040](0040-environment-lighting-and-bloom.md) | Environment lighting from prefiltered HDR images, an eighth texture slot, half-float textures, and bloom |
| [0041](0041-cascade-blending-battery-limit-and-allocations.md) | Blending between shadow cascades, a frame limit on battery with a display refresh hint, and fewer allocations per frame |
| [0042](0042-cooked-levels-of-detail.md) | Levels of detail made at build time by a model cook tool, PC-built or from a vcpkg port, checked and with load-time making as the fallback |
| [0043](0043-crash-uploads-and-texture-cookers.md) | Crash uploads as the `crash_upload` interface over `Platform::post_http`, module-declared Android permissions, and texture cookers chosen per platform |
| [0044](0044-code-health-review.md) | A code health review: per-world state keyed by a world's id, a re-entrant event flush, shared scene readers, the cook tool following the mesh simplifier list, and reading cooked textures as the `texture_decoder` module |
| [0045](0045-installable-sdk.md) | An installable SDK of the engine's sources, found with `find_package(DreamEngine)`, `dream new` with a project template, and games in their own repositories |
| [0046](0046-editor-v1.md) | Editor v1: the scene file edited as a document and the world built from it, components describing their fields, `editor_panel` modules over `debug_ui`, and Play through hot reload |
| [0047](0047-asset-database-and-bundles.md) | The asset database made at build time, with what each asset needs and a failed build for a missing one, and bundles read through the `asset_source` interface: `bundles`, `files` |
| [0048](0048-release-pipeline.md) | The release pipeline: versions from tags, release builds with symbols kept apart, `<game>_release` and `<game>_aab`, and release workflows for the engine and each game |
| [0049](0049-parallax-9-slice-y-sorting-and-animated-tiles.md) | Parallax backgrounds that repeat, 9-slice sprites, layers sorted by height for top-down games, and animated tiles, as settings of the 2D components |
| [0050](0050-tiled-maps.md) | Maps from the Tiled map editor through a `tile_map_format` interface: `tiled`, reading JSON with yyjson, and `null`; layers, tilesets, animations, solid tiles and objects added to the 2D world |
| [0051](0051-feature-samples.md) | A sample for each feature that can be seen, each a scene and a short game with its picture checked on every backend from one template; `module_demo` and the `greeter` interface removed |
| [0052](0052-sprite-atlases.md) | Sprite atlases packed at build time by `dream_atlas_cook` from folders named in `[atlases]`, and sprites drawing a region of their texture, named with `atlas` and `region` |
| [0053](0053-sprites-renderer.md) | The `sprites` renderer module, for games without a 3D scene: sprites, debug lines and the interface, from the forward renderer's source, with only their shaders |
| [0054](0054-particle-curves.md) | Particle curves: color, opacity, size and speed over a particle's life, up to 8 keys each, written as flat lists in scene files |
| [0055](0055-particle-flipbooks.md) | Particle flipbooks: a texture as a grid of frames, played at a rate or once over a particle's life, from a random frame, drawn through a texture rectangle per particle |
| [0056](0056-particle-effect-files.md) | Particle effect files: emitters and a light in a `.effect` file, placed with `particle_effect`, made again when hot reloading reloads the file |
| [0057](0057-trails.md) | Trails: ribbons facing the camera behind particles (`trail_seconds`) and moving entities (`trail`), built by the renderer each frame and drawn with `trails.slang` |
| [0058](0058-soft-particles.md) | Soft particles: slot 1 reads a depth texture, particles drawn in a second HDR pass fade before surfaces; `[renderer] soft_particles`, on for PCs, off for phones |
| [0059](0059-spot-light-shadows.md) | Spot light shadows: `casts_shadows` on spot lights, the nearest up to `[renderer.shadows] spot_lights` drawn into squares below the sun's cascades in the one shadow map, their matrices in the lights' texture |
| [0060](0060-point-light-shadows.md) | Point light shadows: `casts_shadows` on point lights, six views each along the axes, in squares below the spots'; every light's shadow view carries its matrix and square in the lights' texture; `[renderer.shadows] point_lights` |
| [0061](0061-keeping-light-shadows.md) | Keeping lights' shadows: each view redrawn only when a signature of its casters changes, squares cleared with `DepthCompare::Always`; phones redraw beside the sun's cascades; `[renderer.shadows] keep_unchanged` |
| [0062](0062-fewer-light-shadow-samples.md) | Fewer samples of lights' shadows: `[renderer.shadows] light_samples`, 9, 4 or 1 filtered comparisons a pixel, 4 on phones; measured, it saves little on a Mali |
| [0063](0063-light-shadow-shader-variants.md) | Lit shaders without lights' shadows: `forward_*_light_shadows.slang` only for frames with one in view; the Mali cost found to be the shader's size, and viewports and computed point views measured and dropped |
| [0064](0064-compute-shaders.md) | Compute shaders and storage buffers: `create_compute_pipeline`, `BufferUsage::Storage` of 16-byte elements in four slots, `dispatch` outside passes with the barriers placed by each backend; `_compute` shader files |
| [0065](0065-light-sorting-stays-on-the-cpu.md) | Light sorting stays on the CPU: 0.3 ms on a Snapdragon 778G and 1.2 ms on a Helio G95 phone with 245 lights, and the slower phone's GPU is its slow part; set aside until a game needs more than 256 lights |
| [0066](0066-gpu-particles.md) | GPU particles: a `gpu` particle module whose compute shader moves every slot of an emitter while the CPU only keeps count, drawn by the renderer from that buffer, unsorted and without trails; `supports_vertex_storage`, and falling back to the next module listed |
| [0067](0067-gpu-trails.md) | GPU trails, and `gpu` listed first by default: the compute shader keeps each slot's trail points in a fourth buffer, and the renderer draws one ribbon instance a slot from it; samples and the editor list `["gpu", "cpu", "null"]` |
| [0068](0068-root-motion.md) | Root motion: the runtime samples each clip's topmost moved joint, moves and turns the entity by its motion over the ground (or only reports it, or leaves it), and takes that motion out of the pose; a generated walker and `samples/characters` |
| [0069](0069-animation-events.md) | Animation events: named moments of each clip in a `<model>.events.toml` beside the model, read and reloaded with it; `Animation::events()` lists those each update passed, once each, across loops, backward play and long frames, from the clip fading in; footsteps in `samples/characters` |
| [0070](0070-gpu-bursts-in-place.md) | GPU particle bursts each from their own place: owed bursts keep their transform, and those away from the emitter get a birth-only dispatch of their own, so one emitter moved between bursts serves a frame's footsteps |
| [0071](0071-joints-once-per-frame.md) | Joints once per frame: every skinned pose written once into the lights' texture below the lights, each instance carrying where its pose starts, so skinned parts sharing a mesh share draws in every pass; `renderer.max_skinned_joints` |
| [0072](0072-clips-built-at-build-time.md) | Clips built at build time: the model cook tool builds each clip with the platform's animation module into a `.clips` file the runtime reads, checked against the model and the module's form; every key kept by default, `[clips] tolerance` for ozz's key reduction |
| [0073](0073-menu-focus-navigation.md) | Stepping through menus with a gamepad: `GameUi::navigate` and `focus_first`, buttons taking the focus with `nav: auto` in `rmlui`, default `ui_up`/`down`/`left`/`right`/`accept`/`back` actions on the gamepad, repeating while held |
| [0074](0074-rebinding-actions.md) | Rebinding actions while the game runs: `InputActions` reads, sets and resets bindings, catches the next press, and keeps what differs in `user:/input_bindings.toml`, read as the App starts; `binding_label` names inputs as each gamepad family does |
| [0075](0075-aiming-cursor.md) | An on-screen cursor for aiming with a stick: while on, the `cursor_` actions move `pointer_position()`, `UserInterface` draws a reticle on a layer of its own and takes no menu steps, and games turn it on while the player aims |
| [0076](0076-lighter-light-shadow-lookups-on-mali.md) | Lighter light-shadow lookups on Mali GPUs: the lights loop picks a light's index by selects, not a variable index the compiler keeps in memory, and a shadowed light's view is worked out in the shader from its record; about 8 ms off the lights sample on a Mali-G76 |
| [0077](0077-lighter-sun-shadows-on-mali.md) | Lighter sun shadows on Mali GPUs: one cascade read a pixel, the band between cascades dithered instead of blended, and `[renderer.shadows] sun_samples`, 4 on phones; about 2 ms off every frame with the sun's shadows on a Mali-G76 |
| [0078](0078-half-precision-lighting-on-mali.md) | Half-precision lighting math on Mali GPUs: shaders write `half`, and `dream_shader_relax` turns it into 32-bit floats marked RelaxedPrecision, `mediump` in OpenGL ES, at build time; about 1.5 to 2 ms off every lit frame on a Mali-G76 |
| [0079](0079-lighter-gpu-particles-on-mali.md) | Lighter GPU particles on Mali GPUs: only the slots that may hold living particles are drawn, with their trails, and Vulkan's dispatches wait for fragment shaders only when one reads storage buffers; about 0.9 ms off the GPU particles sample on a Mali-G76 |
| [0080](0080-gpu-particles-as-instances.md) | GPU particles read as instances: `CommandList::bind_instance_buffer` draws a storage buffer as per-instance data on every backend, and `gpu` particles share `cpu`'s shader; no faster on a Mali-G76 with Vulkan since ADR 0079, but what `gpu` on Mali GPUs with OpenGL ES needs, with its trails |
| [0081](0081-filtered-shadows-on-every-vulkan-gpu.md) | Filtered shadows on every Vulkan GPU: sampled depth textures are 24-bit where a GPU filters only that, as Adreno GPUs do, and the shaders gather and blend the four nearest comparisons where it filters none, as Xclipse GPUs do (`Device::filters_depth_compares`); the A52s's and A57's Vulkan shadows now match their OpenGL ES ones |
| [0082](0082-buffer-writes-on-mali-opengl-es.md) | Buffer writes on Mali GPUs with OpenGL ES: before writing the frame's vertex memory or the uniform ring after draws, the device sends the draws with `glFlush` and writes through an unsynchronized map; the physics, input and interface samples no longer fail their GPU work every frame on a Mali-G76 |
| [0083](0083-proprietary-sdks-in-game-modules.md) | Proprietary SDKs in the games' own modules: the engine defines `achievements`, `leaderboards`, `billing`, `cloud_saves`, `presence` and `ads`, with `null` and `local` backends, and games add module folders where they implement Steam, Google Play, Apple and console backends; the engine never contains a proprietary SDK |
| [0084](0084-macos-on-moltenvk.md) | macOS on MoltenVK: `macos` presets, a Metal layer for windows, Vulkan's portability extensions, the shadow slot's comparison sampler made immutable, floats read through fast_float, checks drawn one pixel per window unit, and the crash handler, process statistics and heap counting on Apple platforms; every sample's picture matches its reference on an M1 Pro |
| [0085](0085-mac-app-packages.md) | Mac packages: `<game>_package` makes a signed `.app` carrying the Vulkan loader and MoltenVK, which the `vulkan` module loads first, so players need no Vulkan SDK; `.dSYM` symbols and zipped releases with `ditto` |
| [0086](0086-mac-icons-and-textures.md) | Mac app icons from `dream_add_game`'s `ICON`, made into `AppIcon.icns`; the `ktx` decoder tries ASTC 4x4 before BC7, so Apple silicon loads UASTC textures unchanged |
| [0087](0087-apple-silicon-only.md) | Macs with Apple silicon only: no universal binaries or Intel Macs; packages thin the Vulkan loader and MoltenVK to arm64 |
| [0088](0088-ios-on-moltenvk.md) | iOS on MoltenVK: `ios` presets and triplets for iOS 16.3, MoltenVK linked statically through volk's namespace, `SDL_RunApp` as the entry, `.app` and `.ipa` packages with icons and signing from outside the repository; Toppler runs in the Simulator |
| [0089](0089-orientation-and-the-ios-lifecycle.md) | An `[app]` `orientation` setting for phones and tablets, in the iOS `Info.plist` too; lifecycle changes logged and checked on an iPhone; a document's background reaches past the safe area |
| [0090](0090-metal.md) | A `metal` graphics module: Slang's Metal source, checked and with storage buffers renumbered at build time, compiled by the device; every sample's picture matches on a Mac |
| [0091](0091-metal-first.md) | `metal` listed before `vulkan` on Macs and iPhones; shaders compiled into Metal libraries at build time where the Metal Toolchain is installed; Metal measured against MoltenVK |
| [0092](0092-iphone-checks.md) | Every sample's Metal and MoltenVK checks run on an iPhone at full resolution, their pictures compared with each other; one bundle identifier for test builds; start times logged and measured |
| [0093](0093-game-module-folders.md) | Games name module folders of their own in `dream_add_game`, found before the engine's, with an engine backend's name an error; modules declare Android libraries, resources and manifest fragments |
| [0094](0094-store-services.md) | `achievements` and `billing` interfaces: requests start, results arrive as events at a once-a-frame poll; `null` and `local` backends, `local` keeping state in the user folder and answering a frame later; runtime `Achievements` and `Billing` |
| [0095](0095-leaderboards-and-cloud-saves.md) | `leaderboards` (the player's best, ranked; top or around the player) and `cloud_saves` (named slots of bytes; saving over another device's version is a conflict the game resolves) in the shape of ADR 0094, with `null` and `local` backends; runtime `Leaderboards` and `CloudSaves` |
| [0096](0096-presence-and-ads.md) | `presence` (a status sent at most once a poll, the last set) and `ads` (placements whose format and reward are set outside the game; load, show, hide; one full-screen ad at a time; not personalized until `set_personalized(true)`), with `null` and `local` backends; runtime `Presence` and `Ads` |
| [0097](0097-saves.md) | `save_storage` answers at once: `local_files` keeps two copies per slot, written in turn, each with a CRC-32, and reads the newest good one; runtime `Saves` stores the save format's version with each save, upgrades old ones by per-version migrations, and copies saves to `cloud_saves` with the version in front |
| [0098](0098-localization.md) | `localization` modules only read a language's file into a catalog (`po`: gettext, with its plural-rule expressions; `null`); runtime `Localization` chooses the language from the system's preferences (new optional `Platform::preferred_languages`), falls back to the default language and then the key, fills in `{name}` placeholders and plural forms |
| [0099](0099-display-modes.md) | Optional platform capabilities for `Windowed`/`Borderless`/`Fullscreen` and the screen's resolutions (`sdl3` on desktops); optional `Device::set_vsync` (Vulkan mailbox/immediate, Direct3D sync interval 0 with tearing where allowed, WGL/EGL swap interval); runtime `Display` applies `[display]` or the player's saved choice in `user:/settings/display.toml`, falling back when the screen can't show it |
| [0100](0100-translating-ui-documents.md) | Documents mark text with `data-text="key"`; optional `GameUi::set_translator`, `translate_documents` (in place, keeping state) and `load_fallback_font` (`rmlui` fallback faces, `markup` by family); `UserInterface::use_localization` follows the new `LanguageChanged` event and loads `[localization.fonts]`; no languages keeps documents' own text |
| [0101](0101-settings-menu.md) | The runtime's `SettingsMenu` drives an engine-shipped document (`DREAM_SETTINGS_MENU_ASSETS`, `assets:/dream/...`, with Lato and en/es text): display mode, resolution, vsync, three volumes, language, optional Controls; optional `SettingsMenuParts`; volumes and language kept in `user:/settings/preferences.toml`; `Localization` reads the engine's text under the game's; rmlui checkboxes through `set_value` |
| [0102](0102-text-size-and-subtitles.md) | `GameUi::set_text_scale` and `UserInterface::set_text_scale` multiply each document's own font size, so em text grows and dp boxes stay; `overflow: auto` scrolls by wheel, drag and focus in both ui backends; the runtime's `Subtitles` over `assets:/dream/subtitles.rml` (`[subtitles]`, three lines, three sizes); `SettingsMenuParts::text_size` and `subtitles`, kept in `preferences.toml`'s `[accessibility]` |
| [0103](0103-color-filters.md) | `renderer::Frame::color_filter`, a matrix over the finished frame, scene and interface, in a last pass that exists only with one; `Renderer::set_color_filter` with protanopia, deuteranopia and tritanopia, a strength, and `simulate` to see as these players do; `SettingsMenuParts::renderer`, kept in `preferences.toml`'s `[accessibility]` |
| [0104](0104-on-screen-keyboards.md) | `Platform::set_text_input` takes the field typed in, so phones show the keys it needs and slide the picture to keep it in sight; `TextInputClosed`; `GameUi::text_field`, `focus` and `clear_focus`; `UserInterface::is_typing`; the engine's own `OnScreenKeyboard` for gamepads, or every field, from `[on_screen_keyboard]` |
| [0105](0105-graphics-quality.md) | `SceneRenderer::set_quality` lowers shadows, bloom and the scene's size while a game runs; the runtime's `GraphicsQuality` with Low, Medium, High and Automatic, which measures the GPU on a first run with the new `benchmark` interface (`shading`, `null`); `App::set_frame_limit`; `rhi::Device::gpu_name`; their rows in the settings menu |
| [0106](0106-apple-game-modules.md) | Game modules on Macs and iPhones: `APPLE_FRAMEWORKS`, Objective-C++ and Swift sources, and Info.plist and entitlements fragments in `ios` and `macos` folders, merged into packages and checked against the provisioning profile |
| [0107](0107-right-to-left-text-and-mac-displays.md) | Text running right to left in `rmlui`, with Unicode's order from SheenBidi and joined Arabic letters, and documents mirrored through the class `dream_rtl`; vsync on Metal; the Mac's own full screen followed and saved through `platform::DisplayModeChanged`; 120 Hz allowed on ProMotion iPhones |
| [0108](0108-consent-and-analytics.md) | The player's consent for analytics, crash reports and personalized ads, asked first unless the project says `opt_out`; `consent` (`null`, `local`) for forms that aren't the game's; `analytics` (`null`, `local_log`, `posthog`) sent in batches under a random id; HTTP requests from Macs and iPhones; runtime `Consent` and `Analytics` |
| [0109](0109-privacy-on-each-platform.md) | Apple privacy manifests merged from the engine's and modules' fragments; crash reports in the player's data folder in packaged Mac apps; HTTP requests on Linux through the system's libcurl, loaded when needed |
| [0110](0110-sdk-releases-from-every-merge.md) | Every merge into `main` makes an SDK beta, numbered by its pull requests' release labels and published with its files; a checked beta is promoted to stable by hand |
| [0111](0111-apache-license-and-a-cla.md) | The engine is licensed under the Apache License 2.0 from 0.3.0-beta.2, with a `NOTICE`; every contributor signs a CLA once, which a check asks for on their pull request |
| [0112](0112-back-to-mit.md) | Back to the MIT License, without a CLA: the engine is for the maintainer's own games and for anyone to use freely, with paid add-ons as separate code |
| [0113](0113-dream-update.md) | `dream update` makes a game's `vcpkg.json` again from its SDK's, keeping the game's own fields and libraries, and makes its `find_package` ask for the SDK's line; `--check` only reports |
| [0114](0114-net-transport.md) | Online play's first interface, `net_transport`: connections and reliable and unreliable channels through ENet, a `loopback` for tests, searches of the local network, and a simulated worse network for any backend |
| [0115](0115-net-replication.md) | Online play's second interface, `net_replication`: deltas from the state each guest confirmed, others' entities shown smoothly a little behind, and a player's own predicted and corrected, through the runtime's `Replication` |
| [0116](0116-texture-cook-hang.md) | Texture cooks that hung forever: Basis Universal's job pool lost the wake-up that ends its workers, fixed by a patch in a `ktx` overlay port; a cook that runs past a timeout is run again and then fails |
| [0117](0117-dedicated-servers.md) | Dedicated servers: a `headless` platform, `<game>_server` builds from `[modules.server]` and `[server]`, settings given when a program starts, and a Linux container from `tools/server/Dockerfile` |
| [0118](0118-encrypted-transport.md) | Encrypted transport: a `net_crypto` interface with libsodium, and the runtime's `EncryptedTransport`, which agrees on keys for each connection, checks a server's identity and seals every message |
| [0119](0119-online-services.md) | Online services: an `online_services` interface with Nakama over HTTP, a `local` backend for tests, and matchmaking in a Lua module for Nakama that puts two players on a free dedicated server with its key |
| [0120](0120-rollback.md) | Rollback: a `net_rollback` interface whose `inputs` backend guesses the other players' inputs and goes back when a guess was wrong, the runtime's `Rollback` that saves, loads and plays the game's frames, and `core::Fixed` numbers that are the same on every machine |
| [0121](0121-security.md) | Security: limits on what each player sends a host, inputs played at the game's speed and refused by the game when impossible, an `anti_cheat` interface whose `server` backend warns and disconnects, an authoritative `arcade_duo` with a cheating guest in its checks, and every message reader tested with hostile messages |
| [0122](0122-accounts-friends-lobbies.md) | Accounts, bans, friends and lobbies: `online_services` gains names, friends and what they do, lobbies that start on one server together, player verification for servers and bans, through the Nakama module's RPCs polled over HTTP, and `anti_cheat` bans a kicked player's account |
| [0123](0123-relay.md) | A relay: `dream_relay` and its container pass on players' messages, encrypted from player to player, in rooms joined by a 5-letter code; online services sign tickets for signed-in players who aren't banned; `[network.relay]` and `RelayTransport` in the runtime; a lobby with no free server starts on its owner's room |
| [0124](0124-apple-checks-on-a-mac.md) | Apple checks run on a developer's Mac, not in CI: GitHub's arm64 Macs were often unavailable and their Simulator crashed where a Mac's doesn't, and a self-hosted runner would run a public repository's code on a personal machine. Before merging Apple, renderer or shared changes: `macos-debug`, `tools/mac_checks.py` on Metal and MoltenVK, and `tools/iphone_checks.py --simulator` |
| [0125](0125-ipv6.md) | Online play over IPv6: the `enet` module on enet6, ENet with dual-stack IPv4 and IPv6, from an overlay port; hosts on `::` take both; connections resolve to IPv4 where the network has it and IPv6 (NAT64's included) where it hasn't; searches stay on IPv4 |
| [0126](0126-local-network-on-apple-devices.md) | The local network on Apple devices: `enet` declares `NSLocalNetworkUsageDescription`; a search that can't broadcast fails and says why, as on iOS without Apple's multicast entitlement; a host with two connections to one network answers from its routes' address; `arcade_duo`'s online checks run on an iPhone |
| [0127](0127-answering-from-the-address-reached.md) | A host answers each peer from the address the peer reached, through a patch to the enet6 port (`IP_PKTINFO`), so a machine with two connections to one network can be joined at either; not yet on Windows |
| [0128](0128-reconnecting.md) | Reconnecting to a running match: `ReconnectingTransport` above the encryption gives each player a session, numbers reliable messages and keeps them until confirmed, and takes a player who dropped back within `[network.reconnect]`'s grace period, checking the host's identity; games see Waiting and Back; relay rooms wait for a host that dropped, which takes its room back with the room's key |
| [0129](0129-game-versions.md) | Playing only with the same game version: `[network] version`, or the game's own; searches, matchmaking, lobbies and relay rooms carry `<game>@<version>`; a host turns away a player of another version with Refused, saying which side should update; the services name the oldest version they take, and older games hear UpdateRequired at sign-in |
| [0130](0130-running-the-services.md) | Running the online services for real players: `ConnectionGate` limits new connections per address, at once and in time (`[network.connections]`); `DREAM_SETTINGS_FILES` and logs that hide secrets; a health file and the Dockerfile's `HEALTHCHECK`; relays in several regions, picked by region or by the code prefix of a room; `tools/online/production` with HTTPS, secrets, backups and checks |
| [0131](0131-ranked-play.md) | Ranked play: only dedicated servers report results, for matches the services made on them, once; Glicko-2 ratings for each ranked mode (`online_services/ratings.h`, and in Lua); ranked modes set by the services (`DREAM_RANKED_MODES`), paired by rating within a gap that widens as players wait; each player's last 20 matches, leaderboards, and rematches on the same server |
| [0132](0132-arcade-duo-ranked.md) | A ranked mode in `arcade_duo`: `duo_ranked` on servers of its own (`[duo] mode`), matches that end after `match_seconds` or when every crate is down, scores reported by account, a leaver losing, each player's rating change on a results screen, rematches once both ask, and standings with history and the leaderboard; checked locally and through Nakama in CI |
| [0133](0133-realtime-socket.md) | Nakama's realtime socket: WebSockets in `system_http` with each system's own client (WinHTTP, NSURLSession) or the library's own framing over libcurl's or Java's connection; `Platform::open_websocket`; the Nakama module's notifications of lobby and friends' changes; the `nakama` backend listening on its own thread, asking less often while it is open, and polling as before when it isn't |
| [0134](0134-direct-connections.md) | Players connected directly through the relay's addresses: the relay's version 4 tells a host and its guest where it sees each other, with a token, when both allow it (`[network.relay] direct`); `RelayTransport` hosts for them on the socket it reaches the relay from, punches toward the guest with the transport's `punch()`, and keeps the peer the game has, direct or, after `punch_seconds`, through the relay; `Network::direct()`; relays take version-3 games |
| [0135](0135-relevance.md) | Each guest sent only what it may see: `Relevance` on an entity (everyone, near on a grid, its owner, a team, or the game's `is_relevant`), `[replication] relevance` for the rest, `in_sight` over physics rays; `net_replication`'s `host_write_filtered_state`, with the `snapshot` backend keeping each guest's own views, so what one may not see never reaches it and is removed from it; `bytes_per_second`, spent on a guest's own, then nearer and more important entities, and those that waited |
| [0136](0136-android-release-signing.md) | Android releases signed with an upload key kept outside every repository: `DREAM_ANDROID_SIGNING` names its `signing.properties`, only the path reaches the build, and bundles and releases stop without it; Play App Signing holds the app's key; `dream upload-key` makes one; target API 36 |
| [0137](0137-human-made-art.md) | Art in the engine and in games made with it is provided by a person, never made by AI, not even as a stand-in; text for players may be written by AI as a placeholder marked `[PH]` until a person replaces it |
| [0138](0138-icons-on-windows-and-android.md) | One `ICON` for every platform: sizes made at build time by `dream_icon_cook`, in a Windows program's resources and in Android's adaptive icon |
| [0139](0139-secrets-and-untrusted-sizes.md) | Session tokens and room keys straight from the system's randomness; sizes in KTX2 and glTF files checked before they are read; cgltf, miniaudio, dr_libs and brotli patched or updated by overlay ports |
| [0140](0140-workflow-safety.md) | Workflows name every action by its commit and check every download, trying again when a server doesn't answer; no stored tokens; our own compiler setup, in games too; actionlint, zizmor and ShellCheck on every pull request; caches trimmed |
| [0141](0141-checking-libraries.md) | Every library asked about daily in OSV, the online services' containers, Gradle and the workflows' actions too, and its license checked on every pull request; `ktx` without its code that isn't open source |
| [0142](0142-sanitizers-and-fuzzing.md) | The tests run on Linux under AddressSanitizer and UndefinedBehaviorSanitizer, with every module that needs no window; fuzzers for the files and messages the engine reads, on every pull request and for longer twice a week; all of the Windows build's tests under AddressSanitizer every week |
| [0143](0143-material-shaders.md) | Games write shaders for their materials: small Slang files that change the standard surface, chosen by Blender's material names in a file beside the model, with parameters set by name |
| [0144](0144-textures-inside-models.md) | The images inside a `.glb`, as Blender exports them, cooked at build time as their materials use them, and put back in the copy of the model the game ships |
| [0145](0145-libraries-of-each-release.md) | Every release, and the SDK in it, lists its libraries in a CycloneDX file: versions, licenses, sources, our patches and the vulnerabilities that don't affect it; `check_dependencies.py` asks OSV about any release's list |
| [0146](0146-fog.md) | Fog for a scene: a haze over what is far or mist that lies low, over models, the sky, particles and trails, worked out for each pixel by a formula |
| [0147](0147-wind.md) | One wind for a scene, with gusts that cross it, which every material shader can read, so all that bends moves together |
| [0148](0148-box-shadows.md) | Box shadows in RmlUi's interfaces, drawn as triangles, without layers in the renderer; what transforms can and can't do |
| [0149](0149-picking-models.md) | `pick_model` finds the model under a finger by the boxes around its parts, without physics |
| [0150](0150-player-data.md) | What a game keeps online for each player: entries the player's game changes and entries only a dedicated server gives, saved over the copy last seen or not at all |
| [0151](0151-a-record-for-each-player.md) | The Nakama module gives each player, lobby, server and search a storage object of its own, changed together or not at all, so thousands can be online |
| [0152](0152-player-accounts.md) | A player is found again on another device by a recovery code or a linked store account, never merged with another, and can be deleted; `player_account` asks a store who they are |
| [0153](0153-full-checks-before-a-stable.md) | CI builds the samples' GPU checks, which no runner can run, every night instead of for each change; Promote refuses a beta that hasn't passed those full checks |
| [0154](0154-compiler-cache.md) | CI's Windows build reuses what `main` last compiled, with ccache; only `main` writes it, and the full checks and releases compile everything |
| [0155](0155-vibration-and-system-bars.md) | `vibration` shakes the phone a game runs on, through SDL on Android and Core Haptics on iPhones; `[app] hide_system_bars` hides a phone's status and navigation bars |
| [0156](0156-four-numbers-for-each-entity.md) | `more_entity_values` gives material shaders two more numbers for each entity, four in all, and `model_position` tells it where a pixel is on the model |
| [0157](0157-server-crash-reports.md) | Servers in containers keep crash reports in their volume, and the image's build gives, apart, the symbols that name their functions and lines |
| [0158](0158-characters-and-level-collision.md) | `physics3d` gains characters, shapes from models, layers and shape casts, optional for a backend, and `Character3D` walks through a level |
| [0159](0159-mouse-capture.md) | `App::set_mouse_captured` takes the mouse, and `InputActions::mouse_moved` tells how far it went, to turn a camera |
| [0160](0160-camera-rigs.md) | `camera_rig` keeps a camera behind a character, over the shoulder or turning around it, and `FollowCamera` joins it to the input, the walls and the scene |
| [0161](0161-animation-graphs.md) | `animation_graph` chooses and blends a character's clips from a file, in layers that may move only some joints, and `AttachedToJoint` keeps things in its hands |
| [0162](0162-hit-detection.md) | `hit_detection` checks the whole way a weapon went between two frames against the parts of others, and `Hits` joins it to entities and walls |
| [0163](0163-forward-hd-renderer.md) | `forward_hd`, a renderer for PCs: a first pass that leaves depth, normals and motion, ambient occlusion, and temporal anti-aliasing |
| [0164](0164-light-in-fog.md) | Light that shows in the fog with `forward_hd`: the view in boxes, lit and added up in two passes |
| [0165](0165-decals-and-light-patterns.md) | Decals laid over the scene before it is lit, pictures that spot lights shine through, and images of numbers, `DataTextureAsset` |
| [0166](0166-color-grading.md) | Color grading as the scene is tone mapped, by settings and a color table |
| [0167](0167-upscaling.md) | An `upscaler` interface, with AMD's FSR 1, for scenes drawn smaller than the window |
| [0168](0168-pipeline-cache.md) | Pipelines kept between runs, in the player's folder |
| [0169](0169-what-the-graphics-card-can-do.md) | What the graphics card and the renderer can do, for games to ask |
| [0170](0170-loading-in-the-background.md) | Assets and scenes read and decoded on loading threads, uploads that don't wait for the graphics card, and a share of each frame for the rest |
| [0171](0171-level-streaming.md) | A `level_streaming` interface that decides which areas of a level are loaded, and `Level`, which loads and unloads them |

## Template

```markdown
# NNNN. Title

- Status: Proposed | Accepted | Superseded by NNNN
- Date: YYYY-MM-DD

## Context
## Decision
## Consequences
```
| [0172](0172-visibility.md) | A `visibility` interface with `portals`: rooms behind walls and closed doors aren't drawn, but still cast their shadows |
| [0173](0173-world-state.md) | A `world_state` interface with `saved`: what was taken, moved or opened in an area stays so when it unloads, and in saves |
| [0174](0174-interaction.md) | An `interaction` interface with `nearest`, which chooses what the player would use, and `Interactions` in the runtime |
| [0175](0175-prefabs.md) | Prefabs: a group of entities in a scene file of its own, copied into scenes by `prefab`, with `overrides` for one copy; put in place by the scene loader |
| [0176](0176-editor-tools.md) | An `editor_tool` interface with `handles` to move, turn and scale with snapping; selecting several, copying, and a `prefabs` panel in the editor |
| [0177](0177-navigation.md) | A `navigation` interface with `recast`: ways around walls for each kind of walker, worked out on a thread from the static bodies as areas come and go; `Navigator` walks along them |
| [0178](0178-perception.md) | A `perception` interface with `senses`: watchers that see and hear, grow surer of someone and remember where they were |
| [0179](0179-behavior.md) | A `behavior` interface with `tree`: behavior trees in files that choose among actions the runtime and the game carry out |
| [0180](0180-sound-groups-effects-and-echo.md) | Groups of voices, muffling, one echo for the place, and starting on the same sample, in `audio` with `miniaudio`; other modules may lack them |
| [0181](0181-acoustics.md) | An `acoustics` interface with `rooms`: sounds come through doors, are muffled by walls and echo as the room does |
| [0182](0182-layered-music.md) | A `music` interface with `layers`: scores in files whose layers follow the game's values, and pieces that change on a bar |
| [0183](0183-inverse-kinematics.md) | An `inverse_kinematics` interface with `analytic`: feet that stand on stairs and slopes and heads that look at things, after the clips |
| [0184](0184-ragdolls.md) | A `ragdoll` interface with `jointed`: bodies that fall limp from how they stood and get up again, and a swing-twist joint in `physics3d` with `jolt` |
| [0185](0185-skies.md) | A `sky` interface with `atmosphere`: a sky, its light and the sun's color worked out from where the sun is |
| [0186](0186-fog-in-patches.md) | Fog that gathers in patches and drifts, and fog in places of its own, in `forward_hd` |
| [0187](0187-baked-light.md) | A `light_baker` interface with `path_traced`: light for rooms worked out beforehand, kept in points and a picture |
| [0188](0188-reflections-from-the-screen.md) | Reflections of what the last frame showed, in `forward_hd` |
| [0189](0189-any-folder-name-on-windows.md) | Windows gives every program its paths as UTF-8, so games run from a folder with any name |
| [0190](0190-indirect-draws.md) | Draws whose numbers a compute shader writes, in `rhi` |
| [0191](0191-crowds.md) | Crowds in `forward_hd`: the graphics card chooses which of thousands of copies to draw, and how simple |
| [0192](0192-vegetation.md) | A `vegetation` interface with `instanced`: plants that cover the ground by a few settings |
| [0193](0193-water.md) | A `water` interface with `waves`: lakes that show their bottom, mirror their shores and carry what floats |
| [0194](0194-mesh-shaders.md) | A `mesh_clusterer` interface with `meshoptimizer`, and mesh shaders in `rhi` and `forward_hd`: detailed models drawn without the parts that aren't seen |
| [0195](0195-texture-streaming.md) | A `texture_streaming` interface with `mips`: models' textures in memory only as sharp as the view needs |
| [0196](0196-dialogue.md) | A `dialogue` interface with `ink`: conversations written in Ink, which the build compiles, in the player's language |
| [0197](0197-cinematics.md) | A `cinematics` interface with `timeline`: scenes that play by themselves, with shots, moves, lines, lights and sounds from a file |
| [0198](0198-shape-keys.md) | A `shape_keys` interface with `sparse`, and `rhi`'s `update_buffer`: faces that smile, talk and blink, by clips, the game and cinematics |
| [0199](0199-swinging-joints.md) | A `spring_bones` interface with `damped`: hair, coats and tails that swing after the body, in the wind and around it |
| [0200](0200-ray-scenes.md) | A `ray_scene` interface with `hardware`, and ray scenes in `rhi`: the world ready for rays, on graphics cards that trace them |
| [0201](0201-shadows-by-rays.md) | Shadows of the sun and two lamps by rays in `forward_hd`, with a shadow map for what rays don't hit |
| [0202](0202-reflections-and-light-by-rays.md) | Reflections and light between surfaces by rays in `forward_hd`, with characters and cut-out parts in the ray scene |
| [0203](0203-upscaling-over-frames.md) | An upscaler `temporal` that adds up frames as it enlarges them, and what the interface gives it |
| [0204](0204-frame-generation.md) | A `frame_generation` interface with `midway`, and frames of two pictures in `rhi`: a picture between each two frames, shown at an even pace |
| [0205](0205-new-graphics-cards-with-direct3d.md) | Rays and mesh shaders with Direct3D 12, whose shaders get a newer form beside the old one, and frames of two pictures with Direct3D 11 and 12 |
