# DreamEngine

A modular C++20 game engine for Windows, Macs, Android and iPhones, with dedicated servers for
Linux, designed so platforms and subsystems can be swapped through configuration.

Architecture rules and conventions are in [docs/adr](docs/adr/README.md), and what is done and
planned is in the [roadmap](docs/roadmap.md). Each planned piece of work is a
[GitHub issue](https://github.com/jarts301/DreamEngine/issues), which the roadmap links; what a
complete online versus game still needs on Windows, Macs, Android and iPhones is in
[#133](https://github.com/jarts301/DreamEngine/issues/133), in order.

**Guides**, for making games with it:

| Guide | What it covers |
|---|---|
| [Materials](docs/guides/materials.md) | Making models that look right: metallic-roughness textures, normal maps and transparency |
| [Material shaders](docs/guides/material-shaders.md) | Your own looks for Blender materials: wind, dissolving, water or a toon look, on top of the engine's lighting |
| [Lighting](docs/guides/lighting.md) | The sun, point lights and spot lights: placing them, their shadows, and how bright to make them |
| [Environment lighting and bloom](docs/guides/environment.md) | Light from the surroundings, from environment images, and bloom |
| [Skies](docs/guides/sky.md) | A sky that follows the sun, through day, dusk and night, and lights the scene |
| [Light for rooms](docs/guides/baked-light.md) | Light that goes from wall to wall and around corners, worked out while you make a level, and reflections of the room and of what is on screen |
| [Nature](docs/guides/nature.md) | Thousands of plants over the ground by a few settings, and lakes and flooded rooms with waves that things float on |
| [Texture streaming](docs/guides/texture-streaming.md) | Large textures in memory only as sharp as the camera sees them |
| [Fog](docs/guides/fog.md) | A haze over what is far, mist lying in a valley or drifting in patches, and a glow toward the sun |
| [Particles](docs/guides/particles.md) | Emitters and their settings, flipbooks, trails and effect files, on the CPU or the GPU, and how to make common effects |
| [Compute shaders](docs/guides/compute.md) | Work on the GPU that isn't drawing: storage buffers, dispatches, reading results in a draw |
| [2D games](docs/guides/sprites.md) | Sprites, sprite sheets and their animation, tile maps from Tiled, parallax backgrounds and atlases |
| [Animation](docs/guides/animation.md) | Skeletons, skins and clips: playing them, blending them with animation graphs, root motion, events, and making animated models |
| [Characters and cameras](docs/guides/characters.md) | A person who walks through a level in 3D, on stairs, slopes and lifts, levels to collide with, and a camera over the shoulder or turning around them |
| [The editor](docs/guides/editor.md) | Filling a scene: handles, snapping, copying, and prefabs, which are groups of entities used many times |
| [Levels](docs/guides/levels.md) | Large places made of areas that load around the player behind doors, aren't drawn while out of sight and remember what happened in them; things to use; and loading anything else in the background |
| [Fighting](docs/guides/fighting.md) | Weapons held in a hand, the parts of others they hit, and finding out why they miss |
| [Enemies](docs/guides/enemies.md) | Walking around walls to where they are told, seeing and hearing the player, and deciding what to do |
| [Conversations](docs/guides/dialogue.md) | What people say and what the player answers, written as a script in Ink, with translations |
| [Cinematics](docs/guides/cinematics.md) | Scenes that play by themselves: shots, people who walk and talk, lights and sounds on a timeline, which the player can skip |
| [Faces, hair and cloth](docs/guides/faces.md) | Expressions and blinking from a model's shape keys, and hair, coats and tails that swing |
| [Bodies that fit the ground](docs/guides/bodies.md) | Feet on stairs and slopes, heads that look at things, and bodies that fall limp and get up again |
| [Sound](docs/guides/sound.md) | Sounds that come through doors and echo as the room does, groups to muffle and pause, music in layers that follows the game, and what to ask a musician for |
| [Graphics for PCs](docs/guides/pc-graphics.md) | The `forward_hd` renderer: ambient occlusion, smooth edges, light in fog, decals, lights that shine through pictures, color grading, upscaling and frame generation, what they cost, and a player's choice of them |
| [Input](docs/guides/input.md) | Actions, keyboards, touch and gamepads: bindings, menus and aiming with a gamepad, and letting players rebind |
| [Networking](docs/guides/networking.md) | Hosting, searching and joining, sending messages, keeping worlds in step, encryption, playing through a relay, limits on new connections, and testing under a bad network |
| [Dedicated servers](docs/guides/dedicated-servers.md) | Building a game's server, running it in Docker with its secrets and health check, and hosting it |
| [Online services](docs/guides/online-services.md) | Sign-in, matchmaking, names, friends, lobbies and bans through Nakama, the relay and its tickets, relays in several regions, ranked play with ratings, history and leaderboards, and lobbies and friends as they change over the realtime socket |
| [Hosting the online services](docs/guides/hosting.md) | Running Nakama behind HTTPS, relays and servers in several regions for real players, with secrets, backups, health checks and alerts |
| [Releasing on Google Play](docs/guides/google-play.md) | Making an upload key and keeping it safe, signed Android releases, and Play App Signing |
| [Security](docs/guides/security.md) | Trusting no player: limits on what players send, checking their inputs on the host, and warning and disconnecting cheaters |
| [Rollback](docs/guides/rollback.md) | Fights kept alike to the frame from inputs alone: saving, loading and playing frames, and keeping a game deterministic with fixed-point numbers |

**Reports**, on how the engine was checked: [backends](docs/reports/backends.md),
[Android performance and heat](docs/reports/android-performance.md),
[memory budgets](docs/reports/memory-budgets.md),
[reading profiles](docs/reports/reading-profiles.md),
[crash reports](docs/reports/crash-reports.md) and
[PortAudio on Windows](docs/reports/portaudio-on-windows.md).

## Requirements

| Tool | Version | Needed for |
|---|---|---|
| CMake | 3.25 or newer | All builds |
| Ninja | Any recent | All builds |
| [vcpkg](https://github.com/microsoft/vcpkg) | Any; `VCPKG_ROOT` must point to it | All builds |
| Visual Studio C++ tools | 2022 or newer | Windows builds |
| Xcode command-line tools | 16 or newer | macOS builds |
| autoconf, autoconf-archive, automake, libtool | Any; `brew install` or `apt install` them | macOS and Linux builds, where vcpkg builds libsodium with them; on Windows vcpkg brings its own |
| Metal Toolchain | Installed with `xcodebuild -downloadComponent MetalToolchain` | Compiling Metal shaders at build time; without it, games compile them when they first start |
| [Vulkan SDK](https://vulkan.lunarg.com/sdk/home#mac) | 1.4 or newer, installed system-wide; it brings MoltenVK | Running on macOS |
| [Android NDK](https://developer.android.com/ndk/downloads) | r30; `ANDROID_NDK_HOME` must point to it | Android builds |
| [Android SDK](https://developer.android.com/tools/releases/cmdline-tools) | Platform 36, build-tools 35.0.0; `ANDROID_HOME` must point to it | Android APKs |
| JDK | 17 or newer; `JAVA_HOME` must point to it | Android APKs |
| [Docker](https://docs.docker.com/get-started/get-docker/) | Any recent, with Compose | Optional: dedicated servers and the relay in Linux containers, and Nakama for online services |

## Build

Windows builds must run from a **x64 Native Tools Command Prompt**. CLion and Visual Studio set this
environment up for you and list the presets automatically.

Build and run the tests on Windows:

```bash
cmake --workflow --preset windows-debug
```

Build and run the tests on a Mac with Apple silicon, where games draw with Metal, or with Vulkan
through MoltenVK ([ADR 0084](docs/adr/0084-macos-on-moltenvk.md),
[ADR 0091](docs/adr/0091-metal-first.md)). Intel Macs aren't supported
([ADR 0087](docs/adr/0087-apple-silicon-only.md)):

```bash
cmake --workflow --preset macos-debug
```

Build for Android (tests are compiled but not run):

```bash
cmake --workflow --preset android-arm64-debug
```

Build a game's dedicated server for Linux in a container, from any machine with Docker
([Dedicated servers](docs/guides/dedicated-servers.md)); on a Linux machine, the `linux-server`
configure and build presets build only servers:

```bash
docker build -f tools/server/Dockerfile --build-context engine=. \
    --build-arg TARGET=dream_arcade_duo_server -t arcade-duo-server .
```

Build for iOS on a Mac, for the Simulator or for iPhones (`ios-arm64-debug`), which needs the Vulkan
SDK's iOS part, its `MoltenVK.xcframework`. `<game>_package` makes the game's `.app` and `.ipa`
([ADR 0088](docs/adr/0088-ios-on-moltenvk.md)):

```bash
cmake --preset ios-simulator-debug
cmake --build --preset ios-simulator-debug --target dream_toppler_package
xcrun simctl install booted build/ios-simulator-debug/samples/toppler/dream_toppler_package/Toppler.app
xcrun simctl launch booted org.dreamengine.toppler
```

An iPhone build is signed with the certificate `DREAM_IOS_SIGNING_IDENTITY` names and the
provisioning profile `DREAM_IOS_PROVISIONING_PROFILE` points to, set in the environment or on the
command line, never in a committed file. A free Apple ID's personal team, added in Xcode's
settings, makes the certificate. Xcode makes a profile for a bundle identifier when it builds an
app with it, so a throwaway app made with CMake's Xcode generator gets one:

```cmake
# CMakeLists.txt beside an empty main.cpp; configure with -G Xcode -DCMAKE_SYSTEM_NAME=iOS
cmake_minimum_required(VERSION 3.25)
project(profile_app LANGUAGES CXX)
add_executable(profile_app MACOSX_BUNDLE main.cpp)
set_target_properties(profile_app PROPERTIES
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER org.dreamengine.toppler
    XCODE_ATTRIBUTE_DEVELOPMENT_TEAM <your team ID>
    XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic)
```

```bash
xcodebuild -project build/profile_app.xcodeproj -scheme profile_app -destination id=<iPhone UDID> -allowProvisioningUpdates -allowProvisioningDeviceRegistration build
```

The profile lands in `~/Library/Developer/Xcode/UserData/Provisioning Profiles`. Then:

```bash
xcrun devicectl device install app --device <iPhone UDID> build/ios-arm64-debug/samples/toppler/dream_toppler_package/Toppler.app
```

On phones and tablets, iOS and Android alike, a game is shown the ways up its `[app]` table names,
landscape either way in the template and Toppler; it turns with the device when the table names
none ([ADR 0089](docs/adr/0089-orientation-and-the-ios-lifecycle.md)):

```toml
[app]
orientation = "landscape"   # "any" (the default), "landscape" or "portrait".
hide_system_bars = true     # Without the status and navigation bars. false is the default.
```

On desktops, the runtime's `Display` puts the game in a window, a borderless window covering the
screen, or exclusive full screen, and turns vsync on or off while it runs. A first run uses the
project's `[display]` table, and later runs use the player's last choice; `samples/display`
tries each ([ADR 0099](docs/adr/0099-display-modes.md)):

```toml
[display]
mode = "windowed"           # "windowed" (the default), "borderless" or "fullscreen".
vsync = true
```

Without a `width` and `height`, full screen takes the screen's largest resolution, or on a Retina
Mac the desktop's own, where the interface has the same size as in the other modes.

A mode the player chooses with the system's own controls, such as a Mac's green button, is kept
too ([ADR 0107](docs/adr/0107-right-to-left-text-and-mac-displays.md)).

The engine also ships a settings menu with display, volume and language options, ready for a game
to open from its own menus. The player's choices are kept between runs. See the `settings_menu`
sample and [ADR 0101](docs/adr/0101-settings-menu.md):

```cmake
dream_add_game(my_game ... ASSETS assets "${DREAM_SETTINGS_MENU_ASSETS}")
```

```cpp
m_settings.initialize(app, m_interface, {.audio = &m_audio, .display = &m_display, .text = &m_text});
m_settings.open();
```

Players can make the text larger and read what is said in subtitles
([ADR 0102](docs/adr/0102-text-size-and-subtitles.md)), both with rows in that menu. See the
`accessibility` sample:

```cpp
m_subtitles.initialize(app, m_interface);
m_settings.initialize(app, m_interface, {.subtitles = &m_subtitles, .text_size = true});
m_subtitles.show(m_text.text("talk.1"), {.speaker = "Ana"});
```

Color-blind players can choose a filter over the whole picture
([ADR 0103](docs/adr/0103-color-filters.md)), with a row in that menu too. The same call shows a game
as they see it, to check its colors. See the `color_vision` sample:

```cpp
m_settings.initialize(app, m_interface, {.renderer = &m_renderer});
m_renderer.set_color_filter({.vision = runtime::ColorVision::Deuteranopia, .simulate = true});
```

Text fields bring up the keyboard of a phone or tablet, with the keys each needs, and the picture
slides to keep the field in sight. Where the system has none, a gamepad opens the engine's own
([ADR 0104](docs/adr/0104-on-screen-keyboards.md)). Neither needs code. See the `text_fields` sample:

```html
<input id="name" type="text" maxlength="16"/>
<input id="email" type="text" inputmode="email"/>
```

How much is drawn can follow the player's device. On a first run the engine measures the GPU in the
background for a couple of seconds and takes the best of three presets expected to keep 60 frames a
second; the settings menu lets the player choose another, or limit the frame rate
([ADR 0105](docs/adr/0105-graphics-quality.md)). See the `quality` sample:

```cpp
m_quality.initialize(app, m_renderer);
m_settings.initialize(app, m_interface, {.quality = &m_quality, .frame_limit = true});
```

```toml
[modules.android]
benchmark = ["shading", "null"]

[quality]
target_fps = 60
```

Each preset but the Simulator's also has a `-release` version. Output goes to `build/<preset>/`.

Every feature that can be seen has a small sample of its own, such as `samples/materials`,
`samples/shadows` or `samples/forest`; [samples/README.md](samples/README.md) lists them.

## Make a game

A game lives in a repository of its own and uses the engine as an SDK: the engine's sources, which
each game builds with its own module choices, and the `dream` tool in its `bin` folder. Get one of
these, in a folder with a short path:

- **A release**, from the [Releases page](https://github.com/jarts301/DreamEngine/releases): the
  latest stable one, or a beta, made from every merge that gives games something. Download
  `DreamEngine-<version>-sdk-windows.zip` and `SHA256SUMS`, check the zip's checksum, and unzip it
  so that its `bin` folder is `C:/DreamEngineSDK/bin`, for example. Without a tag, `gh release
  download` takes the latest stable release:

  ```powershell
  gh release download --repo jarts301/DreamEngine --pattern "*-sdk-windows.zip" --pattern SHA256SUMS
  (Get-FileHash DreamEngine-*-sdk-windows.zip -Algorithm SHA256).Hash   # compare with SHA256SUMS
  ```

- **Your own build**, installed from any Windows build:

  ```powershell
  cmake --install build/windows-release --prefix C:/DreamEngineSDK
  ```

The SDK records its version: `dream version` prints it, games log it, and `find_package` reports
it. A release's is its tag's, such as `0.3.1`, or a beta's, such as `0.3.2-beta.6`; a local
build's is the line in `CMakeLists.txt` ([the release plan](docs/release-plan.md)). Make a game
with it:

```powershell
C:/DreamEngineSDK/bin/dream.exe new space_crates --id com.studio.spacecrates
```

That makes `space_crates/`, a project ready for `git init`: a `CMakeLists.txt` that calls
`find_package(DreamEngine)`, the engine's presets, a `vcpkg.json` made from the SDK's, a
`dream.toml`, a small game that spins a crate from a scene file, and its assets. Its presets find the
SDK through the `DREAM_ENGINE_SDK` environment variable, as they find vcpkg through `VCPKG_ROOT`:

```powershell
$env:DREAM_ENGINE_SDK = "C:/DreamEngineSDK"
cd space_crates
cmake --preset windows-debug
cmake --build --preset windows-debug
```

A checkout of the engine works as an SDK too: point `DREAM_ENGINE_SDK` at it, and run the `dream`
built in it, `build/<preset>/tools/dream/dream.exe`. Keep games at short paths on Windows, since the
engine builds deep inside the game's build folder. See
[ADR 0045](docs/adr/0045-installable-sdk.md) and the project's own `README.md`.

To move a game to another SDK, run that SDK's `dream` in the game's folder:

```powershell
C:/DreamEngineSDK/bin/dream.exe update
```

It lists the SDK's libraries in the game's `vcpkg.json`, at the SDK's vcpkg baseline, and keeps the
game's own name, version, license and libraries; and makes `find_package` ask for the SDK's version
line, such as `0.3`. It says what it changed, and what it kept that the SDK doesn't list.
`dream update --check` changes nothing and fails if anything would, for a game's CI
([ADR 0113](docs/adr/0113-dream-update.md)).

As the game grows, it adds to what the template has:

- **Engine modules**, by listing them in its `dream.toml`, such as `particles` or `net_transport`;
  each list is per platform ([Choosing modules](#choosing-modules)).
- **Modules of its own**, such as one that calls a store's SDK, in folders named with `MODULE_DIRS`
  in `dream_add_game` (also in [Choosing modules](#choosing-modules)).
- **A dedicated server**, with `SERVER` in `dream_add_game`, a `[modules.server]` list and a
  `[server]` table, built for Linux with `tools/server/Dockerfile`
  ([Dedicated servers](docs/guides/dedicated-servers.md)).
- **Online play**, with the network modules and online services, and Nakama and the relay run
  from `tools/online/` ([Online play](#online-play)).
- **Releases**, from the release workflow the template brings ([Releases](#releases)).

### Art and text are made by people

In the engine and in the games made with it, models, textures, images, icons, animations, fonts,
music, sounds and other art are provided by a person, never made by AI, not even as a stand-in. Text
that players read may be written by AI as a placeholder that starts with `[PH]`, until a person
replaces it with their own. The samples' art and the crate and ground that a new project
starts with were made by scripts before this rule: replace them in your game. `CLAUDE.md`, here and
in each new project, tells AI assistants so. See [ADR 0137](docs/adr/0137-human-made-art.md).

## Edit scenes

The editor opens a project's scene file, shows it, and saves it back:

```powershell
C:/DreamEngineSDK/editor/dream_editor.exe space_crates
```

It opens the scene that the project's `[editor] scene` names, `assets:/scenes/main.toml` by
default, or a scene file given in its place. `[editor] assets` lists the project's asset folders, as
its build's `ASSETS` does, `["assets"]` by default. Each sample has an `[editor]` table, so
`dream_editor samples/render_demo` opens the yard. The Entities panel shows the scene's entities under
their parents, and the Inspector the selected one's components, with a control for each setting:
components describe their fields, and settings they don't describe, such as a game's own
components', get a control by their values' types. Every change shows at once in the view.

| Do | How |
|---|---|
| Select | Click a model, or a light's or camera's cross, or a name in Entities; Ctrl and click for more |
| Move, turn, scale | W, E, R, then drag a handle; G snaps to round numbers, End puts down on what is below |
| Copy, paste, duplicate | Ctrl+C, Ctrl+V, Ctrl+D |
| Use a group many times | Make a prefab of it in the Prefabs panel: changing the prefab changes every copy |
| Look around | Right drag turns, middle drag moves, the wheel goes nearer, F frames the selection |
| Save, undo, redo | Ctrl+S, Ctrl+Z, Ctrl+Y |
| Remove the selected | Delete |
| Play | Saves, builds the game with CMake, and starts it. While it runs, each save reaches it through hot reload |

Play needs CMake on the PATH and a debug build, as `[editor] build` names (`build/windows-debug` by
default). What the game prints goes to `editor_game.log` in that folder. The editor's panels are `editor_panel` modules and its handles an `editor_tool`
module, so a project can add its own. Comments in
a scene, other than those at its top, aren't kept when the editor saves it. See
[The editor](docs/guides/editor.md), and ADRs [0046](docs/adr/0046-editor-v1.md),
[0175](docs/adr/0175-prefabs.md) and [0176](docs/adr/0176-editor-tools.md).

## Run the cube

After building, run the cube on Windows. Space or a click toggles the spin, and Escape quits:

```bash
build/windows-debug/samples/cube/dream_cube/dream_cube.exe
```

It draws with Vulkan, or on a PC without a Vulkan driver with Direct3D 12, then Direct3D 11, as its
`dream.toml` lists. To see the same fixed view on each API, run `dream_cube_vulkan_check`,
`dream_cube_directx12_check` and `dream_cube_directx_check` from their own folders next to it.

To check the Vulkan backend with the Khronos validation layers, configure a build folder of its own
with `-DVCPKG_MANIFEST_FEATURES=vulkan-validation`, and set `VK_LAYER_PATH` to the folder that holds
`VkLayer_khronos_validation.json`, which is `vcpkg_installed/x64-windows/bin` in that build folder:

```powershell
cmake --preset windows-debug -B build/check-validation -DVCPKG_MANIFEST_FEATURES=vulkan-validation
cmake --build build/check-validation
$env:VK_LAYER_PATH = "$PWD\build\check-validation\vcpkg_installed\x64-windows\bin"
```

Debug builds then turn validation on, and log "Vulkan validation is on". Its messages appear in
the engine log as warnings and errors starting with `Vulkan:`. The samples' `_vulkan_check`
programs run clean under it.

There are two DirectX backends, `directx` on Direct3D 11 and `directx12` on Direct3D 12. They load
the same compiled shaders and need nothing installed. Debug builds turn their debug layers on when
Windows' "Graphics Tools" feature is present, and the messages appear in the engine log. See
[ADR 0023](docs/adr/0023-direct3d-12.md).

On Macs and iPhones, `metal` draws with Metal itself, where `vulkan` goes through MoltenVK, and
games list it first. Its shaders are compiled from the same Slang files to the Metal Shading
Language, then into Metal libraries by Xcode's Metal Toolchain. Without the toolchain, the device
compiles the source as games load it, which makes a game's first start take seconds longer. Each
sample has a `_metal_check` program on Macs, compared with the same reference picture;
`MTL_DEBUG_LAYER=1` in the environment turns Metal's validation on. See
[ADR 0090](docs/adr/0090-metal.md) and [ADR 0091](docs/adr/0091-metal-first.md).
`tools/mac_checks.py` runs them all, or MoltenVK's with `--backend vulkan`. CI has no Mac, so run
them before merging a change to Apple code or the renderer
([ADR 0124](docs/adr/0124-apple-checks-on-a-mac.md)):

```bash
MTL_DEBUG_LAYER=1 python3 tools/mac_checks.py
python3 tools/mac_checks.py --backend vulkan
```

On an iPhone, the checks draw at the screen's full resolution, so each sample's Metal picture is
compared with its MoltenVK one instead of the reference. `tools/iphone_checks.py` installs and runs
them all over USB, from a build configured with `DREAM_IOS_TEST_APPLICATION_ID` set to the bundle
identifier your provisioning profile names, and reads each one's start time from the log
([ADR 0092](docs/adr/0092-iphone-checks.md)):

```bash
cmake --preset ios-arm64-release -DDREAM_IOS_TEST_APPLICATION_ID=<your profile's bundle id>
cmake --build build/ios-arm64-release --target dream_cube_metal_check_package dream_cube_vulkan_check_package
python3 tools/iphone_checks.py --device <iPhone UDID> --build build/ios-arm64-release --bundle-id <the same id> cube
```

With `--simulator <UDID>` in place of `--device`, the same checks run in a booted Simulator, from
an `ios-simulator-debug` build, which needs no profile:

```bash
cmake --preset ios-simulator-debug -DDREAM_IOS_TEST_APPLICATION_ID=org.dreamengine.checks
cmake --build build/ios-simulator-debug --target dream_cube_metal_check_package dream_cube_vulkan_check_package
python3 tools/iphone_checks.py --simulator booted --bundle-id org.dreamengine.checks cube
```

`arcade_duo`'s online checks, matches over ENet, through a dedicated server, local online services
and the relay, each in one program, run on an iPhone the same way: build their check packages and
name the sample. Each passes when its log has the line its test on a computer requires, which the
build lists in `samples/arcade_duo/device_checks.tsv`:

```bash
cmake --build build/ios-arm64-debug --target dream_arcade_duo_enet_check_package dream_arcade_duo_relay_check_package
python3 tools/iphone_checks.py --device <iPhone UDID> --bundle-id <the same id> arcade_duo
```

The OpenGL backends are the widest fallback: `opengl` is OpenGL 4.3 on Windows, and `opengles` is
OpenGL ES 3.1 on Android, and on Windows where the GPU driver offers ES contexts, as NVIDIA's does.
Their shaders are compiled from the same Slang files, through SPIR-V and SPIRV-Cross. Each sample
has `_opengl_check` and `_opengles_check` programs on Windows. See
[ADR 0026](docs/adr/0026-opengl.md).

Every backend can draw into textures and read them in later passes: float color targets for HDR,
depth targets for shadow maps, 15 texture slots, one with a shadow comparison sampler, and
depth-only pipelines. `samples/render_targets` uses them all, and its picture matches one reference on every
backend. See [ADR 0027](docs/adr/0027-render-targets.md).

The renderer is a module: a game lists `renderer = ["forward", "null"]` beside its graphics
backends, and the `forward` module's shaders are compiled for it. `null` only clears the window. See
[ADR 0030](docs/adr/0030-renderer-module.md).

The forward renderer draws its scene in HDR, into R11G11B10 float where the device takes it and RGBA16 float
where only that works, and tone-maps it onto the window with Khronos PBR Neutral. Debug lines and
the interface are drawn after, at their exact colors. A `[renderer]` table sets it:

```toml
[renderer]
hdr = "auto"              # "auto", "r11g11b10", "rgba16f" or "off".
tone_mapping = "neutral"  # "neutral" or "none".
exposure = 1.0
```

See [ADR 0028](docs/adr/0028-hdr-and-tone-mapping.md).

The sun casts shadows, in cascades: four of 2048x2048 on PCs, and three of 1024x1024 on phones with at
least 4 GB of memory, with soft edges. `[renderer.shadows]` sets `mode` (`auto`, `on` or `off`),
`resolution`, `cascades`, `distance`, `blend`, the part of each cascade that gives way to the
next, and `sun_samples`, the filtered samples a pixel takes, 9 on PCs and 4 on phones; lights and
meshes take `casts_shadows = false`. See [ADR 0029](docs/adr/0029-directional-shadows.md) and
[ADR 0077](docs/adr/0077-lighter-sun-shadows-on-mali.md).

Parts of models out of the camera's view are skipped, and so are shadow casters outside each
cascade, by boxes worked out when a model loads. `culling = false` under `[renderer]` turns it off.
See [ADR 0031](docs/adr/0031-frustum-culling.md).

Parts that draw the same mesh with the same texture are drawn together, as instances of one draw,
in the scene and in each shadow cascade. When a project lists a `mesh_simplifier`, models get
simpler versions as they load, and the renderer draws the simplest one whose error stays within
`lod_error` pixels on screen (1 by default). `[lods]` sets how many versions are made. The build
makes them ahead of time with its model cook tool, on PC and Android, so detailed models load
several times faster, and the runtime makes them as models load only when that file is missing or
out of date. See [ADR 0032](docs/adr/0032-instancing-and-lods.md) and
[ADR 0042](docs/adr/0042-cooked-levels-of-detail.md).

Surfaces use glTF's metallic-roughness materials: base color, metallic, roughness, normal,
occlusion and emissive maps, lit with a physically based model. Normal maps need tangents, which a
model's file may have; listing `tangent_generator = ["mikktspace", "null"]` makes them for models
that don't. Texture files named like `rock_normal.png` or `rock_orm.png` are cooked as data rather than
colors. Materials can be opaque, cut out by their alpha, as for leaves and fences, or blended,
as for glass, and double-sided. [Materials](docs/guides/materials.md) explains how to make models
that look right, and [ADR 0033](docs/adr/0033-pbr-materials-and-normal-maps.md) and
[ADR 0034](docs/adr/0034-transparency.md) record the design.

A game can write **material shaders**: small Slang files that move vertices, change the surface or
finish the lit color, while the engine keeps doing the lighting, shadows and skinning. A file beside
the model gives them to materials by their names in Blender, with parameters that scenes and code can
change, and each entity can have four numbers of its own while all are still drawn together. See
[Material shaders](docs/guides/material-shaders.md) and
[ADR 0143](docs/adr/0143-material-shaders.md).

A scene's `wind` has a direction, a strength and gusts, which every material shader can read, so
leaves, grass and flags bend together ([ADR 0147](docs/adr/0147-wind.md)):

```toml
[entities.breeze.wind]
direction = [1.0, 0.0, 0.4]
strength = 1.0
gusts = 0.5
```

On Mali phones the lighting math runs partly at 16-bit precision: shaders write `half` for values
that tolerate it, and at build time `dream_shader_relax` turns those into 32-bit floats marked
RelaxedPrecision, `mediump` in OpenGL ES, which GPUs that can't use it ignore. See
[ADR 0078](docs/adr/0078-half-precision-lighting-on-mali.md).

## Lights

Besides the sun, scenes can have point lights and spot lights, which move with their entities:

```toml
[entities.lamp.point_light]
color = [1.0, 0.6, 0.3]
intensity = 3.0
range = 6.0
```

`forward_plus` sorts up to 256 of them into clusters of the view each frame, so each pixel lights
itself only with the lights that reach it; `forward` takes the 16 nearest. They don't cast shadows
yet. `samples/lights` circles 240 of them over a courtyard. [Lighting](docs/guides/lighting.md) explains placing lights and how bright to make them, and
[ADR 0037](docs/adr/0037-point-and-spot-lights.md) records the design.

## Graphics for PCs

`renderer = ["forward_hd", "forward_plus", "forward", "null"]` draws on PCs with ambient occlusion,
which darkens creases and where things stand, and temporal anti-aliasing, which makes edges smooth.
Games' scenes, materials and code stay as they are, and phones keep the lighter renderers. A scene can
then add what only this renderer draws:

- **Light in the fog**, as beams and glows that shadows cut into, with `scattering` in its `fog`.
- **Decals**, such as stains, cracks and puddles, laid over surfaces and lit with them.
- **Lights that shine through a picture**, such as blinds or leaves.
- **Color grading**, by a few numbers or a table made in an image editor.
- **[Light for rooms](#light-for-rooms)**, worked out beforehand, and reflections of what is on screen.
- **[Plants and water](#nature)**, thousands of plants and lakes with waves.
- **[Mesh shaders](docs/guides/pc-graphics.md#very-detailed-models)** for models of hundreds of thousands of triangles, on cards that have them.
- **[Ray tracing](docs/guides/pc-graphics.md#ray-tracing)** on cards that have it: shadows that soften farther on, reflections of what
  the camera doesn't see, and light that goes on from wall to wall, with characters in all three.
- **[Texture streaming](docs/guides/texture-streaming.md)**, so large textures fit in a small graphics card.

For slower graphics cards, and for rays, the scene can be drawn smaller than the window:
`upscaler = ["temporal", "null"]` makes it larger as it adds up frames, which brings back the detail
([ADR 0203](docs/adr/0203-upscaling-over-frames.md)), and `"fsr"`, AMD's FSR 1, costs a little less. `[rhi] pipeline_cache = true` keeps compiled shaders between runs,
and `rhi::Device::features` and `SceneRenderer::features` say what works on the player's card, for a
settings menu.

For fast screens, `frame_generation = ["midway", "null"]` and `[rhi] frame_pairs = true` show a picture
made between each two frames, with Vulkan, Direct3D 11 and 12
([Frame generation](docs/guides/pc-graphics.md#frame-generation)).

`samples/graphics_hd` turns each effect on and off with a key.
[Graphics for PCs](docs/guides/pc-graphics.md) explains the settings, and ADR
[0163](docs/adr/0163-forward-hd-renderer.md), [0164](docs/adr/0164-light-in-fog.md),
[0165](docs/adr/0165-decals-and-light-patterns.md), [0166](docs/adr/0166-color-grading.md),
[0167](docs/adr/0167-upscaling.md), [0168](docs/adr/0168-pipeline-cache.md),
[0169](docs/adr/0169-what-the-graphics-card-can-do.md), [0200](docs/adr/0200-ray-scenes.md),
[0201](docs/adr/0201-shadows-by-rays.md), [0202](docs/adr/0202-reflections-and-light-by-rays.md),
[0204](docs/adr/0204-frame-generation.md) and [0205](docs/adr/0205-new-graphics-cards-with-direct3d.md) record the design.

## Environment lighting and bloom

An `environment` lights the whole scene from an HDR image of its surroundings, which shiny metals
and glass reflect and which can be drawn as the sky; bloom makes light brighter than the screen
glow:

```toml
[entities.sky.environment]
map = "assets:/environments/sky.hdr"
intensity = 0.8
```

The render demo's yard has a generated sky, and `samples/environment` shows it at day, dusk and
night. [Environment lighting and bloom](docs/guides/environment.md)
explains finding images, brightness and tuning bloom, and
[ADR 0040](docs/adr/0040-environment-lighting-and-bloom.md) records the design.

With `sky = ["atmosphere"]` listed, a `sky` in the scene takes the picture's place. It is worked out from
where the sun is, so a game only turns its light, and the sky, the light on everything, the sun's color
and the fog's follow, from noon to night. New skies are made beside the game, on threads of their own. `samples/skies` shows it, [Skies](docs/guides/sky.md) explains
it, and [ADR 0185](docs/adr/0185-skies.md) records the design.

## Light for rooms

A `baked_light` around a room keeps the sky out of it, and holds how light goes on in there from wall to
wall and around corners, with a picture of the room for smooth things to mirror:

```toml
[entities.hall.baked_light]
map = "assets:/light/hall.light"
size = [12.0, 4.0, 8.0]
```

The editor's *Bake light* works it out while you make the level, and the game only reads the file. With
`[renderer] screen_reflections = true`, smooth floors also mirror what is on the screen. `forward_hd` draws both.
`samples/rooms` shows them, [Light for rooms](docs/guides/baked-light.md) explains them, and ADR
[0187](docs/adr/0187-baked-light.md) and [0188](docs/adr/0188-reflections-from-the-screen.md) record the
design.

## Nature

`plants` cover the ground with thousands of copies of a model, and `water` is a lake, a pond or a flooded hall:

```toml
[entities.grass.plants]
model = "assets:/models/grass.glb"
size = [40.0, 40.0]
spacing = 0.4
ground = ["hills"]

[entities.lake.water]
size = [60.0, 40.0]
waves = 0.15
```

They need `vegetation = ["instanced", "null"]` and `water = ["waves", "null"]` listed. With `forward_hd`, the graphics
card itself chooses which plants to draw, and the water shows its bottom, mirrors its shores and has foam.
What has `floats` rides on its waves, and `Waters::at` tells the game how high they are.
`samples/nature` shows them, [Nature](docs/guides/nature.md) explains them, and ADR
[0190](docs/adr/0190-indirect-draws.md) to [0193](docs/adr/0193-water.md) record the design.

## Fog

A `fog` hides what is far from the camera, or lies low as mist, over the scene's models, sky,
particles and trails:

```toml
[entities.mist.fog]
color = [0.72, 0.8, 0.88]
density = 0.09
start = 9.0
falloff = 0.3
```

With `forward_hd`, fog also gathers in patches that drift, and a `fog_patch` is fog in one place, such as
mist in a hollow or a ghost ([ADR 0186](docs/adr/0186-fog-in-patches.md)).

`samples/fog` changes between a mist, a haze, a low sun and none. [Fog](docs/guides/fog.md) explains
its settings, and [ADR 0146](docs/adr/0146-fog.md) records the design.

## Particles

With `particles = ["gpu", "cpu", "null"]` listed and a `runtime::Particles` updated each frame, a
`particle_emitter` gives off particles from its entity: fire, smoke, sparks, dust and magic.
Additive particles glow; alpha ones cover what is behind them.

```toml
[entities.torch.particle_emitter]
blend = "additive"
shape = "cone"
rate = 50.0
lifetime = [0.4, 0.8]
start_color = [1.6, 0.6, 0.16]
end_alpha = 0.0
```

The render demo's yard has a campfire of flames, sparks and textured smoke, and `samples/particles`
adds a fountain, sparkles, snow and explosions set off from code. The `gpu` module moves particles
in compute shaders, tens of thousands at once: `samples/gpu_particles` has about 40,000.
[Particles](docs/guides/particles.md) explains every setting and how to make common effects, and
[ADR 0038](docs/adr/0038-particles.md) records the design.

## Compute shaders

Every graphics backend runs compute shaders, written in Slang like the others: they fill storage
buffers that later dispatches and draws read, for work such as moving particles or sorting lights.
`samples/compute` fills a grid of cells with one and draws them, through the graphics interface
alone. [Compute shaders](docs/guides/compute.md) explains writing and dispatching them, and
[ADR 0064](docs/adr/0064-compute-shaders.md) records the design.

## 2D games

Sprites, sprite sheets with animated clips, and tile maps written as rows of characters, all drawn
through a 2D camera with pixel art kept crisp. Tile maps make their own 2D physics colliders:

```toml
[entities.hero.sprite]
texture = "assets:/sprites/hero.png"
columns = 4
rows = 2

[entities.level.tile_map]
tileset = "assets:/sprites/tiles.png"
solid = [0]
rows = ["....##....", "##########"]

[entities.level.tile_map.legend]
"#" = 0
```

Backgrounds move slower than the level with `parallax` and repeat across the view; a sprite's
`slice` stretches panels without stretching their corners; tiles animate; and a camera's
`y_sort_layers` draw top-down games by height (ADR 0049). Levels can come from the
[Tiled](https://www.mapeditor.org/) map editor, read by the `tiled` module (ADR 0050):

```toml
[entities.garden.tile_map_file]
file = "assets:/maps/garden.tmj"
```

An `[atlases.<name>]` table in `dream.toml` packs a folder of images into one at build time, and
sprites name its regions with `atlas` and `region`, so they are drawn together (ADR 0052).
A game with no 3D scene lists `renderer = ["sprites", "null"]`, which draws only 2D and ships
only the shaders it needs (ADR 0053).

`samples/platformer` is a small 2D platformer with a tile map level, an animated hero, coins and
touch controls, and `samples/top_down` a garden made in Tiled. [2D games](docs/guides/sprites.md)
explains sprites, animation, tile maps, Tiled maps, atlases and making the art, and
[ADR 0039](docs/adr/0039-sprites-and-tile-maps.md) records the design.

## Animation

Skinned glTF models load with their skeleton and animations, and are skinned on the GPU on every
graphics backend. With `animation = ["ozz", "null"]` listed and a `runtime::Animation` updated each
frame, an `animator` in a scene file plays a clip, and `Animation::play` fades between clips:

```toml
[entities.hero.animator]
clip = "walk"
```

ozz-animation (MIT) comes from an overlay port in `cmake/ports`, which the presets list, as do
Jolt 5.7.0, newer than vcpkg's baseline has (ADR 0048), the versions of cgltf, miniaudio,
dr_libs and brotli that fix published vulnerabilities (ADR 0139), and stb with a mistake in reading
PNG files corrected (ADR 0142), and inkcpp and inkle's `inklecate` (both MIT), which vcpkg doesn't
have (ADR 0196). The render
demo's tentacle has two clips; N or a gamepad's north button fades between them, and
`samples/animation` plays them at other speeds, backward and once. A clip that walks over the
ground carries its entity on with it, feet planted: root motion, which `samples/characters` shows
with walkers lapping an oval. Moments in a clip, such as footsteps, are events, written in a small
file beside the model and listed by `Animation::events()` as clips pass them; the walkers kick up
dust at each step. Every pose is sent to the GPU once a frame, and characters sharing a mesh share
their draws, so crowds stay cheap; `[demo] crowd = 100` adds a hundred walkers to the sample. The
build builds every model's clips, so games read them rather than building them as models load.
With `animation_graph = ["graph"]` listed too, a small file chooses the clips: blended by speed or
direction, changing with what happens, and with the arms doing one thing while the legs do another.
Things can hang on a character's joints, such as a sword in its hand.
[Animation](docs/guides/animation.md) explains how to export animated models from Blender and play
them, and [ADR 0036](docs/adr/0036-skeletal-animation.md),
[ADR 0068](docs/adr/0068-root-motion.md), [ADR 0069](docs/adr/0069-animation-events.md),
[ADR 0071](docs/adr/0071-joints-once-per-frame.md),
[ADR 0072](docs/adr/0072-clips-built-at-build-time.md) and
[ADR 0161](docs/adr/0161-animation-graphs.md) record the design.

## Characters and cameras

With `physics3d = ["jolt"]`, an entity with a `character` walks through the level: up stairs and
slopes, along walls, on lifts, crouching and pushing what is light enough. Levels collide with the
triangles of a model, and bodies are in layers, which say what collides with what. `FollowCamera`,
with `camera_rig = ["third_person"]` listed, keeps the scene's camera behind the character, out of
the walls: over the shoulder, closer to aim, or turning around it with an enemy kept in view.

`samples/third_person` is a yard of plain shapes to try it in.
[Characters and cameras](docs/guides/characters.md) explains each part, and
[ADR 0158](docs/adr/0158-characters-and-level-collision.md) and
[ADR 0160](docs/adr/0160-camera-rigs.md) record the design.

## Levels that load around the player

With `level_streaming = ["areas"]` listed, a level is made of areas, each a scene with doors to
others. `runtime::Level` loads those near the player while the game runs and takes away those left
behind, so connected places need no loading screen. Rooms behind walls and closed doors aren't drawn
(`visibility`), what the player took, moved or opened stays so (`world_state`), and `interaction`
finds what they would use, such as a lever or a key. Assets and scenes can also load in the background
on their own, with `load_in_background`: threads read and decode them, and each frame spends a set
time, `[loading] milliseconds`, on the rest. With `texture_streaming = ["mips", "null"]`, models' textures come only as
sharp as the camera sees them ([Texture streaming](docs/guides/texture-streaming.md)).

`samples/places` is four rooms in a row behind doors.
[Levels](docs/guides/levels.md) explains how to make one, and
ADRs [0170](docs/adr/0170-loading-in-the-background.md),
[0171](docs/adr/0171-level-streaming.md), [0172](docs/adr/0172-visibility.md),
[0173](docs/adr/0173-world-state.md) and [0174](docs/adr/0174-interaction.md) record the design.

## Fighting

With `hit_detection = ["sweep"]` listed, a weapon hits the parts of others that it passes through as
it swings. The whole way it went between two frames counts, so a fast one skips nobody, and walls
stop it. The game decides what a hit does.

`samples/combat` has a walker with a sword and three dummies to hit.
[Fighting](docs/guides/fighting.md) explains how, and
[ADR 0162](docs/adr/0162-hit-detection.md) records the design.

## Enemies

With `navigation = ["recast"]`, `perception = ["senses"]` and `behavior = ["tree"]` listed, characters
walk around walls and each other to where they are told, notice the player by sight and by sound, and
decide what to do by a tree in a file: walk their rounds, look into a noise, chase, attack, search and
give up. The level needs no map of ways: they come from its static bodies, also as areas load.

`samples/enemies` has two guards in a house.
[Enemies](docs/guides/enemies.md) explains how to make one, and ADRs
[0177](docs/adr/0177-navigation.md), [0178](docs/adr/0178-perception.md) and
[0179](docs/adr/0179-behavior.md) record the design.

## Conversations

With `dialogue = ["ink"]` listed, people talk and the player answers. A writer writes it as a script in
[Ink](https://www.inklestudios.com/ink/), inkle's free language, with choices, variables and calls to the
game, and the build compiles it and points out mistakes. `runtime::Conversation` says who speaks, in the
player's language, and keeps what was said for the game's save.

`samples/dialogue` has a keeper with a lamp to light.
[Conversations](docs/guides/dialogue.md) explains how to write and show one, and
[ADR 0196](docs/adr/0196-dialogue.md) records the design.

## Cinematics

With `cinematics = ["timeline"]` listed, `runtime::Cinematics` plays scenes by themselves. A file says what
happens when: shots of the camera, where people walk and which clips they play, lines of a conversation,
lights, sounds, and events for the game. Time waits while the player has to answer. Skipping leaves
everything as if it had been played, and saving the file plays it again.

`samples/cinematics` has two people who meet at night.
[Cinematics](docs/guides/cinematics.md) explains the file, and
[ADR 0197](docs/adr/0197-cinematics.md) records the design.

## Faces, hair and cloth

With `shape_keys = ["sparse"]` listed, people smile, talk and blink with the shape keys of their models, as their
clips, the game or a cinematic say. With `spring_bones = ["damped"]`, chains of joints swing after the body, such as
hair, coats and tails, and the wind blows them.

`samples/faces` has both, with plain shapes.
[Faces, hair and cloth](docs/guides/faces.md) explains how, and ADRs
[0198](docs/adr/0198-shape-keys.md) and [0199](docs/adr/0199-swinging-joints.md) record the design.

## Bodies that fit the ground

With `inverse_kinematics = ["analytic"]` listed, feet stand on the steps and slopes under them, whatever
clip plays, and heads turn to look at things. With `ragdoll = ["jointed"]`, a body falls limp from the
pose it is in, down the stairs if there are any, and gets up again when the game says so.

`samples/bodies` has people on stairs and a slope, who can be shoved.
[Bodies that fit the ground](docs/guides/bodies.md) explains how, and ADRs
[0183](docs/adr/0183-inverse-kinematics.md) and [0184](docs/adr/0184-ragdolls.md) record the design.

## Sound

With `acoustics = ["rooms"]` listed, a sound in the next room is heard from the doorway, grows dull as
the door closes, and echoes as the room around the player does. The rooms are boxes in the scene. With
`music = ["layers"]`, music is made of parts that come in as the game grows tense, and one piece gives
way to another on a bar. Sounds can be put in groups, to pause, fade or muffle the world at once.

`samples/acoustics` has a radio behind a door and a clock in a hall that echoes.
[Sound](docs/guides/sound.md) explains how to use it, and what to ask a musician and a sound designer
for. ADRs [0180](docs/adr/0180-sound-groups-effects-and-echo.md),
[0181](docs/adr/0181-acoustics.md) and [0182](docs/adr/0182-layered-music.md) record the design.

## Input and gamepads

Games read named actions, which `[input.actions]` in `dream.toml` binds to keys, mouse buttons,
touch and gamepad buttons, sticks and triggers. Listing `input_device = ["sdl3_gamepad", "null"]`
brings gamepads, through SDL3, on Windows and Android:

```toml
[input.actions]
jump = ["key:space", "touch", "gamepad:south"]
move_left = ["key:a", "gamepad:left_stick_left", "gamepad:dpad_left"]
move_right = ["key:d", "gamepad:left_stick_right", "gamepad:dpad_right"]
```

Sticks and triggers are analog: `app.input().axis("move_left", "move_right")` goes from -1 to 1
with keys and sticks alike. In the render demo, the left stick, the d-pad or WASD orbit the camera,
and the triggers zoom; `samples/input` shows each action's state and strength as it changes.
[Input](docs/guides/input.md) explains bindings, deadzones, several
players and rumble, and [ADR 0035](docs/adr/0035-gamepads.md) records the design. Menus made with
the `ui` interface step with the d-pad or left stick and click with the south button, and style
sheets mark the focus with `:focus-visible` ([ADR 0073](docs/adr/0073-menu-focus-navigation.md)).
Players can rebind actions in a controls screen, kept for the next run
([ADR 0074](docs/adr/0074-rebinding-actions.md)), and games that aim with the pointer can be aimed
with a stick, through an on-screen cursor ([ADR 0075](docs/adr/0075-aiming-cursor.md)). Phones
vibrate with `app.vibrate`, once a `vibration` module is listed
([ADR 0155](docs/adr/0155-vibration-and-system-bars.md)). `app.set_mouse_captured(true)` hides the
pointer, for a mouse that turns the camera ([ADR 0159](docs/adr/0159-mouse-capture.md)).

## Online play

Games play over a network through six modules, each listed only by the games that need it
([Networking](docs/guides/networking.md)):

- **Connections**: with `net_transport = ["enet", "null"]`, the runtime's `Network` hosts, searches
  the local network for hosts and connects, and sends messages that must arrive or that are better
  lost than late. `[network.simulate]` adds latency, jitter and loss, to try a game on a worse
  network ([ADR 0114](docs/adr/0114-net-transport.md)).
- **Worlds kept in step**: with `net_replication = ["snapshot", "null"]`, the runtime's
  `Replication` sends guests what changed in the host's world, shows others' things moving smoothly
  a little behind, and shows a player's own actions at once, correcting them when the host's answer
  comes ([ADR 0115](docs/adr/0115-net-replication.md)). Each player can be sent only what they may
  see: entities near them, their own, their team's, or what the game decides, such as by line of
  sight, so a changed program can't see through fog of war, and a budget a second spends each
  player's bandwidth on what is nearer and matters more
  ([Networking](docs/guides/networking.md#sending-each-player-only-what-they-may-see),
  [ADR 0135](docs/adr/0135-relevance.md)).
- **Rollback**: with `net_rollback = ["inputs", "null"]`, for fighting games and other fast games
  between a few players, every player's program runs the whole game and only inputs are sent. The
  runtime's `Rollback` guesses the others' inputs, and when a guess was wrong loads the state from
  before it and plays the frames since again. The game keeps its state in integers and
  `core::Fixed` numbers, the same on every machine, and checksums find one that isn't
  deterministic ([Rollback](docs/guides/rollback.md), [ADR 0120](docs/adr/0120-rollback.md)).
- **Encryption**: with `net_crypto = ["sodium", "null"]`, every message is encrypted, and players
  can insist on a server's key ([ADR 0118](docs/adr/0118-encrypted-transport.md)).
- **Cheat checks**: a host trusts no player. Its `Network` limits what each player sends, and
  `Replication` plays inputs at the game's speed; the game refuses impossible inputs with
  `reject_input`. With `anti_cheat = ["server", "null"]`, the runtime's `AntiCheat` scores each
  player's reports, warns them, then disconnects them, and with `[anti_cheat] ban_minutes` bans
  their account ([Security](docs/guides/security.md), [ADR 0121](docs/adr/0121-security.md)).
  The tokens that let a dropped player back in, and the relay's room keys, come from the system's
  secure randomness, and error messages leave sessions and keys out of the addresses they name
  ([ADR 0139](docs/adr/0139-secrets-and-untrusted-sizes.md)).
- **Online services**: with `online_services = ["nakama", "null"]`, players sign in and matchmaking
  puts them on a free dedicated server through Nakama, a game server you run yourself, with the
  engine's matchmaking module and a Docker Compose file in `tools/online/`
  ([Online services](docs/guides/online-services.md),
  [ADR 0119](docs/adr/0119-online-services.md)).
- **Friends and lobbies**: players choose names, add friends and see what they are doing, and
  gather in lobbies, by invite or a short code, with chat and ready, whose owner starts them on one
  server together. Servers learn which account each player is, and can ban it. Over Nakama's
  realtime socket, a WebSocket each system's own client opens, lobbies and friends change as they
  happen rather than at the next poll
  ([Online services](docs/guides/online-services.md),
  [ADR 0122](docs/adr/0122-accounts-friends-lobbies.md),
  [ADR 0133](docs/adr/0133-realtime-socket.md)).
- **Ranked play**: the modes the services rank pair players by Glicko-2 skill rating, widening the
  range as they wait, on dedicated servers, which report each match's result once. Players see
  their last matches and a leaderboard, and a server can start a rematch for the same players.
  `arcade_duo` has a ranked mode, with matches that end, a results screen with each rating's
  change, rematches, and its standings
  ([Online services](docs/guides/online-services.md#ranked-play),
  [ADR 0131](docs/adr/0131-ranked-play.md), [ADR 0132](docs/adr/0132-arcade-duo-ranked.md)). A game
  keeps data for each player there too: what their game saves, such as a deck, and what only a
  dedicated server gives, such as coins ([ADR 0150](docs/adr/0150-player-data.md)). One Nakama
  serves thousands of players online ([ADR 0151](docs/adr/0151-a-record-for-each-player.md)).
- **Getting a player back**: people play at once with no account, and a recovery code or a linked store
  account finds the same player on another device. They can delete their player too
  ([Online services](docs/guides/online-services.md#getting-a-player-back-on-another-device),
  [ADR 0152](docs/adr/0152-player-accounts.md)).
- **A relay**: players who can't reach each other, such as two at home, play through `dream_relay`:
  the host opens a room and gets a short code, and the others join by it. Messages stay encrypted
  from player to player, and online services give signed-in players who aren't banned a ticket
  for it. A lobby with no free server can start on its owner's room. `[network.relay]` says where
  the relay is, and it runs in a container beside Nakama. Where both players' routers let them, a
  host and its guest then connect directly, from the addresses the relay saw, and leave the relay
  out of the match; where they don't, they play through it
  ([Networking](docs/guides/networking.md#through-a-relay), [ADR 0123](docs/adr/0123-relay.md),
  [ADR 0134](docs/adr/0134-direct-connections.md)).
- **Coming back to a match**: a player whose phone shows another app, or goes from Wi-Fi to mobile
  data, connects again by itself and plays on, within 15 seconds; reliable messages sent meanwhile
  arrive once, and the game hears Waiting and Back for a countdown. On a server, the local network
  or the relay, whose rooms wait for a host that dropped
  ([Networking](docs/guides/networking.md#when-a-player-drops),
  [ADR 0128](docs/adr/0128-reconnecting.md)).
- **Game versions**: players meet only players of their own version, `[network] version` or the
  game's own. Searches, matchmaking, lobbies and relay rooms match it, and a host turns away a
  player of another version, saying which side should update. The services can name the oldest
  version they take, and an older game hears UpdateRequired when it signs in
  ([Networking](docs/guides/networking.md#game-versions),
  [ADR 0129](docs/adr/0129-game-versions.md)).
- **Running it for real players**: hosts drop floods of new connections before spending anything
  on them (`[network.connections]`). Servers read secrets from files and keep them out of their
  logs, and their containers report their health. Relays can run in several regions, with tickets
  saying which to use. `tools/online/production` runs Nakama behind HTTPS with backups, and relays
  and servers on machines in each region, with checks that post alerts
  ([Hosting the online services](docs/guides/hosting.md),
  [ADR 0130](docs/adr/0130-running-the-services.md)).

A game's host can be one of the players or a dedicated server: `dream_add_game(... SERVER)` builds
`<game>_server` with the modules in `[modules.server]`, such as the `headless` platform, and
`tools/server/Dockerfile` puts it in a Linux container
([Dedicated servers](docs/guides/dedicated-servers.md),
[ADR 0117](docs/adr/0117-dedicated-servers.md)).

`samples/arcade_duo` is the arcade for two players and uses all of it: "Play online" finds a match
on a server, "Play ranked" a ranked one, whose results change both players' ratings, with a
rematch after and "Standings" for the player's matches and the leaderboard, "With a friend" has
names, friends and a lobby, "Host online" opens a room on the relay
whose code the other player types, "Host a match" and "Join a match" play on the local network, and
an address joins a server directly. `dream_arcade_duo_server` is its dedicated server. Its checks
play whole matches under a simulated network, one through friends and a lobby, two ranked ones
with a rematch between them, four through a relay,
one of them handed out for a region and one that goes on to connect directly,
three where a player drops for three seconds and comes back, one where a host turns away a guest
of an older version, one where each player has a secret mark the other is never sent, and one with
a cheating guest that the server refuses, disconnects and bans while the honest one
plays on; CI plays one against its server in a container, and others found through Nakama, by
matchmaking, by a lobby, by a lobby over the realtime socket with polling every 10 seconds, and
ranked, through the relay's container, which Nakama hands out as a relay of
its own, with a cheater banned. `samples/rollback_duel` is a duel for two players kept alike by rollback, on the
local network or at an address; its checks play both players at 150 ms and 5% loss and compare the
two fights to the frame, one with a player dropping for three seconds in the middle.

## Screenshot tests

A `[screenshot]` table in a game's `dream.toml` captures one frame, saves it as `screenshot.png` in
the folder the game was started from (on phones, the app's own files), and compares it with a
reference image, failing the run if they differ by more than a tolerance:

```toml
[screenshot]
frame = 60                                    # Counting from 0.
reference = "assets:/screenshots/title.png"   # Optional. Without it, the frame is only saved.
```

The cube, the render demo, the arcade and Toppler have `_warp_check` and `_directx12_warp_check`
programs that do this on Windows' software rasterizer with Direct3D 11 and 12, which CTest runs, and
their Vulkan and DirectX checks do it on the GPU. To update a reference, run the check and copy the capture it saves into the sample's
`tests/reference/screenshots/`. See [ADR 0021](docs/adr/0021-screenshot-tests.md).

Checks run unattended, so every sample's test configuration hides its window and mutes its audio:

```toml
[app]
window = "hidden"   # "normal" (the default), "background" or "hidden".

[audio]
muted = true        # Every bus plays at 0.
```

`hidden` never shows the window, and drawing and captures still work on all five PC graphics
backends. `background` shows it without taking the keyboard or coming to the front, for watching
a run without being interrupted. While muted, a game still reads back the bus volumes it sets, so
a game that saves its player's volumes doesn't save silence. Both settings are ignored on Android,
where the game fills the screen.

## Cooked textures and packages

PNG files in a `textures` folder among a game's assets are cooked at build time into KTX2 files,
which the game transcodes to BC7 on PCs and ASTC on phones and Apple silicon, with their mipmaps
made in advance. A model that names `textures/crate.png` loads the cooked `textures/crate.ktx2`. The
images inside a `.glb`, as Blender exports them, are cooked too, each as its material uses it ([ADR
0144](docs/adr/0144-textures-inside-models.md)). A texture or an image can take
up to 512 MB once decoded, enough for 16384x16384 compressed or 8192x8192 uncompressed. A project
picks its texture cooker in `dream.toml`, for every platform or one, such as smaller ETC1S files on phones:

```toml
[cook]
textures = "ktx2_uastc"      # The default. Or "ktx2_etc1s", smaller; or "none", the PNGs.

[cook.android]
textures = "ktx2_etc1s"
```

A game whose textures are cooked reads them with the `ktx` texture decoder, which it lists for
each platform, as `texture_decoder = ["ktx", "null"]`; the build stops with that line if it is
missing. A game that cooks none needn't list it, and links no KTX library.

Configure with `-DDREAM_COOK_TEXTURES=OFF` to ship the PNGs for every game. See
[ADR 0043](docs/adr/0043-crash-uploads-and-texture-cookers.md) and
[ADR 0044](docs/adr/0044-code-health-review.md).

On PC, `cmake --build <folder> --target <game>_package` puts the program and an `assets.pak`
holding all its assets in `<game>_package/`, ready to hand out. See
[ADR 0024](docs/adr/0024-texture-cooking.md). On macOS it makes `<game>_package/<name>.app`, which
carries the Vulkan loader and MoltenVK from the Vulkan SDK, so players need no SDK; see
[ADR 0085](docs/adr/0085-mac-app-packages.md).

## The game's icon

`dream_add_game`'s `ICON` names one square PNG of at least 1024x1024, and the build makes every
platform's icon from it: in the `.exe`, for Explorer, the taskbar and the window; in the APK and the
App Bundle, as an adaptive icon for each screen density; and in the `.app` on Macs and iPhones. They
are made again when the image changes, and the build stops, saying why, if it can't be used. A game
without an `ICON` has the engine's, `cmake/icons/dream_engine.png`, as the samples and the editor do.

```cmake
dream_add_game(my_game
    ICON icon.png
    ...
```

Draw to the edges, with no transparent parts, and keep the subject inside the middle two thirds:
phones cut the corners off, many to a circle. See
[ADR 0138](docs/adr/0138-icons-on-windows-and-android.md) and
[ADR 0086](docs/adr/0086-mac-icons-and-textures.md).

## Releases

A game's version comes from its project, as `project(my_game VERSION 1.4.2)`, or from a release's
tag. The game knows it as `runtime::game_version()`, its log's first line and its crash reports name
it, and it is in the program's file properties on Windows and the APK's `versionName` and
`versionCode` on Android (1.4.2 is 10402).

`cmake --build --preset windows-release --target <game>_release` makes the game's release in
`<build>/<game>_release`: the package as `<game>-<version>-windows.zip`, and the program's symbols
apart, as `<game>-<version>-windows-symbols.zip`, to read its crash reports with. On macOS, with
the `macos-release` preset, it zips the `.app` and its `.dSYM` the same way. On Android it makes
the APK, the App Bundle that Google Play takes (also `<game>_aab`), and the library's symbols; the
bundle carries them for Play too. Release builds keep their symbols, apart from what ships.

On Windows, a game runs from a folder with any name, also one with letters that the system's language
lacks, from Windows 10 1903 on ([ADR 0189](docs/adr/0189-any-folder-name-on-windows.md)).

Android releases are signed with the game's upload key, kept outside every repository:
`dream upload-key <folder>` makes one, and `DREAM_ANDROID_SIGNING` names its `signing.properties`.
Without it, the release and the bundle stop; `debug` instead makes one to test, which Google Play
refuses. See [Releasing on Google Play](docs/guides/google-play.md) and
[ADR 0136](docs/adr/0136-android-release-signing.md).

Each project from `dream new` has a release workflow: pushing a tag such as `v1.4.2` builds the
Windows and Android releases on a self-hosted runner and publishes them as a draft of the game's
GitHub release, symbols included, to check and publish by hand, and uploads the symbols to Sentry when the repository sets that up. See
[ADR 0048](docs/adr/0048-release-pipeline.md). The engine publishes its SDK by itself instead: each
merge that gives games something makes a beta on the
[Releases page](https://github.com/jarts301/DreamEngine/releases), such as `engine-v0.3.2-beta.6`,
and a checked beta is promoted to stable from the Actions tab, which also deletes the betas no longer
needed, and asks for one command from the owner's PC when a workflow file changed after the beta. See
[ADR 0110](docs/adr/0110-sdk-releases-from-every-merge.md).

CI runs every test for each pull request, but leaves out the samples' GPU checks, which its machines
can't run, with `-DDREAM_BUILD_GPU_CHECKS=OFF`. Its full checks build those too, every night, and a
beta becomes stable only once its commit has passed them. See
[ADR 0153](docs/adr/0153-full-checks-before-a-stable.md).

CI's Windows build also reuses what `main` last compiled, with [ccache](https://ccache.dev), and
compiles only what a pull request changes. The full checks and releases compile everything. A build
on a PC can do the same, with ccache on the `PATH`:
`-DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded`. See
[ADR 0154](docs/adr/0154-compiler-cache.md).

The engine's workflows and each game's name the actions they use by their commits, and the engine's
check every file they download, and try again when a server doesn't answer; CI checks the workflows
and shell scripts themselves on every pull request. See [ADR 0140](docs/adr/0140-workflow-safety.md).

`python tools/check_dependencies.py vulnerabilities` asks [OSV](https://osv.dev) which published
vulnerabilities the engine's libraries and its workflows' actions have, as a workflow does every day,
and `licenses` checks that each library's license is one the engine allows, as CI does. See
[ADR 0141](docs/adr/0141-checking-libraries.md). To report a vulnerability in the engine, see
[SECURITY.md](SECURITY.md).

Each release lists its libraries in `DreamEngine-<version>-libraries.cdx.json`, which is also in the
SDK as `libraries.cdx.json`. To ask whether a release you made a game with has a library with a
vulnerability published since:

```bash
python tools/check_dependencies.py vulnerabilities --release C:/DreamEngineSDK/libraries.cdx.json
```

See [ADR 0145](docs/adr/0145-libraries-of-each-release.md).

The `linux-sanitize` and `windows-sanitize` presets run the tests with checks of every use of memory,
and build the fuzzers in `fuzz/`, which give the engine broken files and messages to find what crashes
it. CI runs both on Linux for every pull request, and the fuzzers for longer twice a week. Once a week
it also runs all of the Windows build's tests with those checks, from `windows-full-sanitize`.
[Fuzzing](docs/guides/fuzzing.md) says how to run them; see
[ADR 0142](docs/adr/0142-sanitizers-and-fuzzing.md).

The release notes list each merged pull request under Breaking changes, Features or Fixes, from its
release label; they are the engine's changelog. A breaking change's pull request says in its
**Upgrading** section what a game must change, and a check refuses one without it.

## Asset database and bundles

Each build writes `asset_database.toml` among a game's assets: every file, its kind, its size, the
files it needs (a scene's models and sounds, a model's textures, a page's style sheets), and its
bundle. A scene or page that names a file the assets don't have fails the build, naming both. A
game reads the database as `app.asset_database()`, to ask, say, all a scene needs.

A project can ship parts of its assets apart, in bundles, such as a level and what only it uses:

```toml
[bundles.forest]
roots = ["assets:/scenes/forest.toml"]

[modules.windows]
asset_source = ["bundles"]    # Needed with bundles; the build says so.
```

A bundle holds its roots and what they need, except what another bundle also needs, which stays in
the base. On PC, the package has `forest.pak` beside `assets.pak`. A game mounts a bundle before it
loads from it, with `app.asset_source()->mount("forest")`, and unmounts it when done, which a
[level](docs/guides/levels.md) does for its areas; reading a file
of a bundle that isn't mounted fails, during development too. `samples/scene_demo` ships each of
its scenes in a bundle. See [ADR 0047](docs/adr/0047-asset-database-and-bundles.md).

## Hot reload

In debug builds on PC, a running game reloads its shaders, models and textures when their files
change, and publishes `ScenesChanged` when a scene file it loaded changed, so the game can load it
again. Edit the source, then build only the game's assets while it keeps running:

```bash
cmake --build build/windows-debug --target dream_render_demo_assets
```

The game logs each asset it reloads. `[hot_reload] enabled = false` turns it off. See
[ADR 0025](docs/adr/0025-hot-reload.md).

## Play Toppler

Toppler is a small physics puzzle built on the engine: knock every gold crate down within each
level's throws, by tapping or clicking where a ball should land. With a gamepad, either stick aims
a cursor and the right trigger or the south button throws. Escape, Back on Android, or Start on a
gamepad pauses.
After building, run it on Windows:

```bash
build/windows-debug/samples/toppler/dream_toppler/dream_toppler.exe
```

On Android, its APK target is `dream_toppler_apk`. Its levels are scene files in
`samples/toppler/assets/levels/`, and its progress is saved in the engine's user storage. See
[ADR 0020](docs/adr/0020-first-game.md).

## Android APK

The targets are `dream_cube_apk`, `dream_hello_game_apk` and `dream_toppler_apk`, among others.
Build a game's APK, then install it on a phone connected by USB with debugging enabled:

```bash
cmake --build --preset android-arm64-debug --target dream_hello_game_apk
```

```bash
adb install -r build/android-arm64-debug/samples/hello_game/dream_hello_game_apk/app/outputs/apk/debug/app-debug.apk
```

Engine messages appear in Logcat:

```bash
adb logcat DreamEngine:V SDL:V *:S
```

The APK contains only `arm64-v8a` code, so it needs a real device rather than an x86-64 emulator.

## Choosing modules

A project picks its backends in a TOML file, with one priority list per interface and platform.
[samples/physics_demo/dream.toml](samples/physics_demo/dream.toml) is an example:

```toml
[modules.windows]
physics3d = ["jolt", "impulse"]
```

Only the listed backends are compiled, and the first one that starts is used. To build your own
program with them, call `dream_link_modules(<target> CONFIG <file>)` in CMake and
`core::ModuleProject::load` at startup. See [ADR 0006](docs/adr/0006-module-system.md).

A game can write modules of its own, such as one that calls a store's SDK, in folders laid out as
the engine's `modules` folder, `<folder>/<interface>/<backend>/CMakeLists.txt`, and name them with
`MODULE_DIRS` in `dream_add_game`. Its `dream.toml` then lists them like the engine's; a name
already used by an engine backend for the same interface is an error. On Android, a module can add
libraries with `ANDROID_DEPENDENCIES` in `dream_add_module`, and Java code, resources and manifest
elements in its `android` folder. On Macs and iPhones, it links system frameworks with
`APPLE_FRAMEWORKS`, has Objective-C++ in `.mm` files and Swift once its `CMakeLists.txt` calls
`enable_language(Swift)`, and adds Info.plist keys and entitlements in its `ios` and `macos`
folders. See [ADR 0093](docs/adr/0093-game-module-folders.md) and
[ADR 0106](docs/adr/0106-apple-game-modules.md), and
[samples/hello_game/tests/modules](samples/hello_game/tests/modules) for an example.

Graphics, physics, audio and the game interface each have two real backends, switched by
editing a list. Each one below runs the arcade sample to the same result on the platforms marked,
checked on a PC and a phone as described in [Backends](docs/reports/backends.md):

| Interface | Backends | Windows | Android | Notes |
|---|---|---|---|---|
| `rhi` | `vulkan`, `directx12`, `directx`, `opengl`, `opengles`, `metal`, `null` | all but `metal` | `vulkan`, `opengles`, `null` | `directx` is Direct3D 11. `metal` is for Macs and iPhones (ADR 0090). A game's shaders are compiled for whichever its list names. |
| `renderer` | `forward_hd`, `forward_plus`, `forward`, `sprites`, `null` | all | all | `forward_hd` is for PCs, with ambient occlusion, temporal anti-aliasing, light in fog, decals, color grading, baked light, reflections from the screen, crowds of plants, water, mesh shaders, and shadows, reflections and light by rays (ADR 0163 to 0166, 0187, 0188, 0191, 0193, 0194, 0201 and 0202). `forward_plus` takes up to 256 point and spot lights in clusters, `forward` the 16 nearest; both bring the same shaders. `sprites` draws only 2D, with three of them (ADR 0053). `null` only clears the window. |
| `ray_scene` | `hardware`, `null` | all | all | Keeps the world ready for rays, with which `forward_hd` finds shadows, reflections and light between surfaces, on graphics cards that trace them, with `vulkan` or `directx12` and `[rhi] ray_tracing = true`; with `null`, or elsewhere, there are shadow maps and even light. Optional; see [Graphics for PCs](docs/guides/pc-graphics.md#ray-tracing). |
| `upscaler` | `temporal`, `fsr`, `null` | all | all | Makes a scene drawn smaller than the window larger, with `forward_hd`: `temporal` adds up frames as it does, which keeps the most detail; `fsr` is AMD's FSR 1, for any graphics card; with `null`, or none listed, the scene is stretched. Optional; see [Graphics for PCs](docs/guides/pc-graphics.md#upscaling). |
| `frame_generation` | `midway`, `null` | all | all | Makes a picture between each two frames, from how everything moved, with `forward_hd`. Shown with `vulkan`, `directx12` and `directx` and `[rhi] frame_pairs = true`, on graphics cards that can show one picture while they draw the next; with `null`, or elsewhere, only drawn frames are shown. Optional; see [Graphics for PCs](docs/guides/pc-graphics.md#frame-generation). |
| `mesh_simplifier` | `meshoptimizer`, `null` | all | all | Makes the simpler versions of models that the renderer draws far away. Optional. |
| `mesh_clusterer` | `meshoptimizer`, `null` | all | all | Splits detailed models into clusters, which `forward_hd` with `vulkan` or `directx12` draws with mesh shaders where the graphics card has them, leaving out what isn't seen; `null` makes none. Optional; see [Graphics for PCs](docs/guides/pc-graphics.md#very-detailed-models). |
| `tangent_generator` | `mikktspace`, `null` | all | all | Makes tangents for normal maps on models exported without them. Optional. |
| `texture_decoder` | `ktx`, `null` | all | all | Reads the textures the build cooked. Needed, first in the list, by every game whose textures are cooked; the build says so. |
| `texture_streaming` | `mips`, `null` | all | all | Decides how sharp each of the models' cooked textures is in memory: `mips` as the view needs, within a budget; `null` loads them whole. Optional; see [Texture streaming](docs/guides/texture-streaming.md). |
| `input_device` | `sdl3_gamepad`, `null` | all | all | Gamepads, bound to the same actions as keys. Optional. |
| `vibration` | `sdl3_haptic`, `core_haptics`, `null` | `null` | `sdl3_haptic`, `null` | Shakes the phone the game runs on: `sdl3_haptic` on Android, `core_haptics` on iPhones. Optional. |
| `animation` | `ozz`, `null` | all | all | Plays skeletal animation; `null` leaves models at rest. Optional. |
| `animation_graph` | `graph`, `null` | all | all | Chooses and blends a character's clips from a graph file; `null` plays none. Optional; see [Animation](docs/guides/animation.md#animation-graphs). |
| `physics3d` | `jolt`, `impulse`, `null` | all | all | `impulse` is the engine's own library, without characters, layers or models' shapes ([ADR 0158](docs/adr/0158-characters-and-level-collision.md)). |
| `camera_rig` | `third_person`, `null` | all | all | Moves the camera behind a character: `third_person` over its shoulder or turning around it, `null` leaves the scene's camera alone. Optional; see [Characters and cameras](docs/guides/characters.md). |
| `level_streaming` | `areas`, `null` | all | all | Decides which areas of a level are loaded: `areas` those near the player, by doors or distance; `null` all of them. Optional; see [Levels](docs/guides/levels.md). |
| `visibility` | `portals`, `null` | all | all | Decides which places the camera sees: `portals` looks through the openings between them; `null` sees all. Optional; see [Levels](docs/guides/levels.md#not-drawing-what-is-behind-walls). |
| `world_state` | `saved`, `null` | all | all | Keeps what happened in the world, for areas that come back and for saves; `null` forgets. Optional; see [Levels](docs/guides/levels.md#rooms-that-remember). |
| `interaction` | `nearest`, `null` | all | all | Chooses what the player would use: `nearest` by distance and where they look; `null` nothing. Optional; see [Levels](docs/guides/levels.md#things-to-use). |
| `hit_detection` | `sweep`, `null` | all | all | Finds what weapons hit as they swing, along the whole way between two frames; `null` finds nothing. Optional; see [Fighting](docs/guides/fighting.md). |
| `navigation` | `recast`, `null` | all | all | Finds ways through the level for characters, with Recast and Detour, on a thread of its own; `null` finds none. Optional; see [Enemies](docs/guides/enemies.md). |
| `dialogue` | `ink`, `null` | all | all | Runs conversations: `ink` plays those written in Ink, which the build compiles; `null` has nobody say anything. Optional; see [Conversations](docs/guides/dialogue.md). |
| `cinematics` | `timeline`, `null` | all | all | Decides what happens when in scenes that play by themselves: `timeline` reads it from a file; `null` ends each as it begins. Optional; see [Cinematics](docs/guides/cinematics.md). |
| `perception` | `senses`, `null` | all | all | What enemies see and hear, how sure they are and what they remember; `null` notices nobody. Optional; see [Enemies](docs/guides/enemies.md#seeing-and-hearing). |
| `behavior` | `tree`, `null` | all | all | Decides what enemies do: `tree` by behavior trees in files; `null` nothing. Optional; see [Enemies](docs/guides/enemies.md#deciding). |
| `sky` | `atmosphere`, `null` | all | all | The sky and its light from where the sun is; `null` is gray. Optional; see [Skies](docs/guides/sky.md). |
| `vegetation` | `instanced`, `null` | all | all | Covers the ground with plants by a few settings; `null` grows none. Optional; see [Nature](docs/guides/nature.md#plants). |
| `water` | `waves`, `null` | all | all | The waves on lakes and ponds: `waves` as the wind raises them; `null` keeps water still. Optional; see [Nature](docs/guides/nature.md#water). |
| `light_baker` | `path_traced`, `null` | all | all | Works out the light of rooms while a level is made, by following rays on the processor; `null` gives none. A finished game needs none; see [Light for rooms](docs/guides/baked-light.md). |
| `inverse_kinematics` | `analytic`, `null` | all | all | Bends poses to fit the ground and to look at things; `null` leaves them to their clips. Optional; see [Bodies that fit the ground](docs/guides/bodies.md#feet). |
| `ragdoll` | `jointed`, `null` | all | all | Bodies that fall limp; `null` leaves them standing. Optional, and best with `jolt`; see [Bodies that fit the ground](docs/guides/bodies.md#falling). |
| `shape_keys` | `sparse`, `null` | all | all | Gives faces their expressions; `null` keeps them at rest. Optional; see [Faces](docs/guides/faces.md#faces). |
| `spring_bones` | `damped`, `null` | all | all | Swings hair, coats and tails; `null` leaves them to their clips. Optional; see [Faces, hair and cloth](docs/guides/faces.md#hair-coats-and-tails). |
| `acoustics` | `rooms`, `null` | all | all | Where sounds in other rooms are heard from, how walls and doors muffle them and how rooms echo; `null` leaves them as they are. Optional, and needs `miniaudio`; see [Sound](docs/guides/sound.md#rooms-and-doors). |
| `music` | `layers`, `null` | all | all | Music that follows the game: `layers` by scores in files; `null` plays none. Optional; see [Sound](docs/guides/sound.md#music-that-follows-the-game). |
| `physics2d` | `box2d`, `chipmunk`, `null` | all | all | `chipmunk` has no continuous collision. |
| `audio` | `miniaudio`, `portaudio`, `null` | all | `miniaudio`, `null` | PortAudio has no Android output, and no groups, effects or echo ([Sound](docs/guides/sound.md)). |
| `ui` | `rmlui`, `markup`, `null` | all | all | Both read the same RML and RCSS files. `markup` is the engine's own library, without `box-shadow` ([ADR 0148](docs/adr/0148-box-shadows.md)). |
| `debug_ui` | `imgui`, `null` | all | all | |
| `editor_panel` | `hierarchy`, `prefabs`, `inspector`, `null` | all | — | The editor's panels: every one listed is created. Only the editor lists them; see [Edit scenes](#edit-scenes). |
| `editor_tool` | `handles`, `null` | all | — | What the pointer does in the editor's scene view: `handles` moves, turns and scales, with snapping; `null` only selects. Only the editor lists it; see [The editor](docs/guides/editor.md). |
| `platform` | `sdl3`, `headless`, `null` | all | all | `headless` is for dedicated servers: no window, real files, HTTP requests through the system's client, and it runs until stopped; see [Dedicated servers](docs/guides/dedicated-servers.md). |
| `profiler` | `timeline`, `null` | all | all | `timeline` saves a trace to open in Perfetto; see [Profiling](#profiling). |
| `asset_source` | `bundles`, `files`, `null` | all | all | Where assets are read from: `bundles` ships a project's bundles apart and reads them while mounted. Optional; without it the platform reads them. See [Asset database and bundles](#asset-database-and-bundles). |
| `tile_map_format` | `tiled`, `null` | all | all | Reads maps made in a map editor: `tiled` reads Tiled's JSON maps and tilesets. Optional; see [2D games](docs/guides/sprites.md). |
| `achievements` | `local`, `null` | all | all | A store's achievements, as events once a frame; `local` keeps them on the device. Stores' backends are game modules. See the `stores` sample and [ADR 0094](docs/adr/0094-store-services.md). |
| `billing` | `local`, `null` | all | all | In-app purchases, as events once a frame; `local` sells what its configuration lists, for free, to test a game's shop. Stores' backends are game modules (ADR 0094). |
| `leaderboards` | `local`, `null` | all | all | Scores and their ranks, as events once a frame; `local` keeps the player's best on the device, among others' scores its configuration lists. Stores' backends are game modules ([ADR 0095](docs/adr/0095-leaderboards-and-cloud-saves.md)). |
| `cloud_saves` | `local`, `null` | all | all | Named save slots shared by a player's devices, with conflicts for the game to resolve; `local` plays the cloud in the user folder, and tries conflicts with two device names. Stores' backends are game modules (ADR 0095). |
| `presence` | `local`, `null` | all | all | What friends see the player doing, sent at most once a frame; `local` logs it. Stores' backends are game modules ([ADR 0096](docs/adr/0096-presence-and-ads.md)). |
| `ads` | `local`, `null` | all | all | Banners, full-screen and rewarded ads by placement, as events once a frame, not personalized until the game says so; `local` plays an ad's events without showing one. Ad networks' backends are game modules (ADR 0096). |
| `save_storage` | `local_files`, `null` | all | all | Where saves are kept: `local_files` keeps two copies of each slot with checksums, so a write cut short, or a full disk, never loses the last good one. The runtime's `Saves` upgrades old save formats and copies saves to `cloud_saves`. See the `saves` sample and [ADR 0097](docs/adr/0097-saves.md). |
| `benchmark` | `shading`, `null` | all | all | Measures how fast the GPU is while the game runs, for the runtime's `GraphicsQuality` to choose a preset: `shading` times lit, textured pixels drawn off screen. Optional; without it the choice goes by the machine's memory ([ADR 0105](docs/adr/0105-graphics-quality.md)). |
| `net_transport` | `enet`, `loopback`, `null` | all | all | Connections, with reliable and unreliable channels, and searches for hosts on the local network: `enet` sends them over UDP, and punches through a host's router toward a player the relay told it of, `loopback` within the program, for tests. The runtime's `Network` can make any of them a worse network, with `[network.simulate]`, and encrypts them with a `net_crypto` module. See the `arcade_duo` sample and [ADR 0114](docs/adr/0114-net-transport.md). |
| `net_crypto` | `sodium`, `null` | all | all | Encrypts every message the `Network` sends: `sodium` uses libsodium for keys agreed for each connection, a host's identity that players can insist on, and sealed messages. See [ADR 0118](docs/adr/0118-encrypted-transport.md). |
| `anti_cheat` | `server`, `null` | all | all | Decides what to do about a player's reports of sending too much, playing faster than the game, impossible inputs or desyncs: `server` keeps a score from weighted reports that falls with time, warns, then disconnects, and can ban the player's account through online services. The runtime's `AntiCheat` joins it to the network and to `Replication` or `Rollback`. See [Security](docs/guides/security.md) and [ADR 0121](docs/adr/0121-security.md). |
| `online_services` | `nakama`, `local`, `null` | all | all | Signs players in and finds them matches: `nakama` through a Nakama server over HTTP, whose matchmaking module puts two players on a free dedicated server with its address and key; `local` within one program, for tests. Servers offer themselves to it. Players have names, friends and what they are doing, and lobbies that start on one server together, or on the relay, which change as they happen over Nakama's realtime socket; servers verify players and ban them; players get tickets for the relay. Ranked modes pair players by skill rating, servers report results, and players read their history and leaderboards. See [Online services](docs/guides/online-services.md), [ADR 0119](docs/adr/0119-online-services.md), [ADR 0122](docs/adr/0122-accounts-friends-lobbies.md), [ADR 0123](docs/adr/0123-relay.md) and [ADR 0131](docs/adr/0131-ranked-play.md). |
| `player_account` | `local`, `null` | all | all | Asks a store which account a player has, for `online_services` to link to their player and find them again on another device: `local` makes one up, for tests. Real stores' are game modules. See [Online services](docs/guides/online-services.md#getting-a-player-back-on-another-device) and [ADR 0152](docs/adr/0152-player-accounts.md). |
| `net_rollback` | `inputs`, `null` | all | all | Keeps deterministic games alike from inputs alone: `inputs` sends each player's inputs with those not yet confirmed, guesses the others', says when to go back and play again, and compares checksums. The runtime's `Rollback` saves, loads and plays the game's frames. See the `rollback_duel` sample, [Rollback](docs/guides/rollback.md) and [ADR 0120](docs/adr/0120-rollback.md). |
| `net_replication` | `snapshot`, `null` | all | all | Turns states of the world and players' inputs into messages: `snapshot` sends each guest what changed since the state it confirmed, or since its own view when it may see only part of the world, and every input with the ones before, so a lost one arrives with the next. The runtime's `Replication` sends a game's `Replicated` entities, interpolates others' and predicts a player's own. See the `arcade_duo` sample and [ADR 0115](docs/adr/0115-net-replication.md). |
| `localization` | `po`, `null` | all | all | Reads a language's translations: `po` reads gettext's files, which translators' tools write. The runtime's `Localization` picks the system's language, fills in placeholders and chooses plural forms; `null` shows keys as themselves. See the `localization` sample and [ADR 0098](docs/adr/0098-localization.md). Documents' elements marked `data-text="key"` are translated through `UserInterface::use_localization`, as in the `ui` sample ([ADR 0100](docs/adr/0100-translating-ui-documents.md)). Languages written right to left, such as Arabic, need the `rmlui` module, and style sheets mirror their layout under the class `dream_rtl` ([ADR 0107](docs/adr/0107-right-to-left-text-and-mac-displays.md)). |
| `crash_upload` | `sentry`, `backtrace`, `null` | all | all | Uploads saved crash reports in the background at the next start, once the player agrees. Optional; see [crash reports](docs/reports/crash-reports.md). |
| `consent` | `local`, `null` | all | all | Consent forms that aren't the game's own, such as Apple's tracking prompt; `local` plays one's answers. Platforms' and ad networks' forms are game modules. The runtime's `Consent` keeps the player's answers about analytics, crash reports and personalized ads, and nothing is sent until they agree. Optional. See the `privacy` sample and [ADR 0108](docs/adr/0108-consent-and-analytics.md). |
| `analytics` | `posthog`, `local_log`, `null` | all | all | Events about how the game is played, sent in batches once the player agrees, under a random id; `local_log` only logs them. Optional (ADR 0108). Apple packages declare what it and `crash_upload` collect (ADR 0109). |

```toml
[modules.windows]
rhi = ["directx12", "vulkan", "null"]
physics3d = ["impulse"]
ui = ["markup"]
```

Shaders declare their bindings for both graphics APIs; see
[ADR 0013](docs/adr/0013-directx-and-shader-formats.md). The engine's own backends are built on
[libraries](libraries/README.md) of their own; see
[ADR 0014](docs/adr/0014-more-backends-and-libraries.md).

## Profiling

List a profiler for a platform, and the game saves a trace of each run when it ends. Open the file
at [ui.perfetto.dev](https://ui.perfetto.dev) or in Chrome's `chrome://tracing`:

```toml
[modules.windows]
profiler = ["timeline"]

[profiler.timeline]
path = "trace.json"   # Relative to the starting folder; on Android, the app's files folder.
start_frame = 0       # Frames to skip before recording, such as while loading.
frames = 0            # How many frames to record. 0 means until the end.
```

The engine already measures its main loop, physics, rendering, audio, loading and jobs. Games and
backends add their own zones with the macros in `dream/core/profile.h`:

```cpp
#include "dream/core/profile.h"

void Enemies::update() {
    DREAM_PROFILE_ZONE("Enemies");               // Measures the rest of the scope.
    DREAM_PROFILE_VALUE("Enemies alive", count); // Drawn as a graph over time.
}
```

Profiles also record frame time, the main thread's CPU work and the GPU's time per frame, heap
allocations per frame, process memory, CPU usage, video memory and counts such as draw calls and
physics bodies. When the
game ends, the log sums each one up with its minimum, mean, 95th and 99th percentile, and maximum.
[Reading profiles](docs/reports/reading-profiles.md) explains what each value means and how to read
it.

`samples/arcade_demo` saves `dream_arcade_trace.json` this way on Windows and Linux. Configuring
with `-DDREAM_PROFILING=OFF` removes the zones from the build entirely. See
[ADR 0015](docs/adr/0015-profiling.md) and [ADR 0016](docs/adr/0016-profiling-resources.md).

## Running out of memory

Every game watches its memory and the system's. When memory runs low, `Game::on_low_memory` is
called so the game can free some, new assets are refused while it is critically low, and an
emergency reserve lets an allocation that fails succeed, instead of the game crashing. A game can
also give itself a budget:

```toml
[memory]
budget_mb = 2048   # The most private memory the game means to use.
```

[Memory budgets](docs/reports/memory-budgets.md) describes the strategy and what a game should do.
See [ADR 0018](docs/adr/0018-memory-budgets.md).

## Crash reports

When a game or the engine crashes on Windows or Linux, a report is written to `crash_reports/`
with the reason, the frame, the modules in use, memory, the last log lines and the stack, and on
Windows a minidump beside it that Visual Studio opens at the crash. To try it, crash on purpose:

```toml
[crash_report]
simulate = "null_pointer"    # Or "stack_overflow", "abort", "assert", ... "none" turns it off.
simulate_after_frames = 300
```

A dedicated server in a container keeps its reports in its volume, and its image's build gives the
symbols that read them ([ADR 0157](docs/adr/0157-server-crash-reports.md)).

[Crash reports](docs/reports/crash-reports.md) explains how to read them. See
[ADR 0019](docs/adr/0019-crash-reports.md).

To check the layer rules locally (needs Python 3):

```bash
python tools/check_layers.py
```

## CLion

Use a preset profile, because CLion's default `Debug` profile does not use vcpkg. In
**Settings > Build, Execution, Deployment > CMake**, enable a preset profile and disable `Debug`.

If `VCPKG_ROOT` and `ANDROID_NDK_HOME` are not set on your system, create a `CMakeUserPresets.json`
(ignored by Git) with presets that set them under `environment` and inherit from the presets above.

## Non-English Visual Studio

Ninja finds a source file's headers by matching the compiler's "including file" message. In a
non-English Visual Studio that text can contain accented letters, and their bytes depend on the
console code page. If the console differs between configuring and building, as it can in an IDE,
editing a header silently stops rebuilding the files that use it, which can cause strange crashes.

To avoid this, install Visual Studio's English language pack (**Visual Studio Installer > Modify >
Language packs**). The Windows presets set `VSLANG=1033`, which makes the compiler use it. CLion
doesn't apply that setting when building, so with CLion also remove the other language, leaving
English as the only one. Then reconfigure from scratch and rebuild.

To check a build folder, this should print no lines:

```bash
ninja -C build/windows-debug -t deps | grep "#deps 0,"
```

Without the language pack, rebuild the project after editing a header.

## License

DreamEngine is licensed under the [MIT License](LICENSE). Games made with it may be closed-source
and sold; a game that ships the engine keeps its copyright notice, for example on its credits or
licenses screen, beside those of the third-party libraries it uses (ADR 0022). The `fsr` upscaler's shaders are AMD's, under the MIT
License, with the notice in each file. `0.3.0-beta.2` alone
was released under the Apache License 2.0 ([ADR 0112](docs/adr/0112-back-to-mit.md)).
Contributions are accepted under the MIT License. The license gives no right to use the
DreamEngine name for another product.
