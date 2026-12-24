# __GAME_TITLE__

A game made with [DreamEngine](https://github.com/jarts301/DreamEngine), from its project template
(`dream new __GAME_NAME__`).

## Building

The build needs DreamEngine's SDK and the tools the engine's README lists for each platform:
CMake 3.25 or later, Ninja, vcpkg, and Visual Studio 2022 on Windows, Xcode's command-line tools,
the Metal Toolchain (`xcodebuild -downloadComponent MetalToolchain`) and the Vulkan SDK, which
brings MoltenVK, on macOS, or the Android NDK for Android.
Two environment variables tell the presets where things are:

| Variable | Names |
|---|---|
| `DREAM_ENGINE_SDK` | The SDK's folder: a [release](https://github.com/jarts301/DreamEngine/releases) unzipped, an installed SDK, or a checkout of the engine |
| `VCPKG_ROOT` | Your vcpkg folder |

On Windows, in a Visual Studio x64 developer prompt:

```powershell
cmake --preset windows-debug
cmake --build --preset windows-debug
build\windows-debug\__GAME_NAME__\__GAME_NAME__.exe
```

The first configure builds the engine's libraries with vcpkg, which takes a while; later ones reuse
them. The engine itself builds inside the game's build folder, with only the modules `dream.toml`
lists.

On a Mac with Apple silicon (Intel Macs aren't supported):

```sh
cmake --preset macos-debug
cmake --build --preset macos-debug
build/macos-debug/__GAME_NAME__/__GAME_NAME__
```

For an iPhone, `ios-arm64-debug`, or the Simulator, `ios-simulator-debug`, the
`__GAME_NAME___package` target makes the game's `.app` and `.ipa`. An iPhone build is signed with
`DREAM_IOS_SIGNING_IDENTITY` and `DREAM_IOS_PROVISIONING_PROFILE`, set in the environment.

For Android, set `ANDROID_NDK_HOME` and `ANDROID_HOME` as well, then:

```powershell
cmake --preset android-arm64-debug
cmake --build --preset android-arm64-debug --target __GAME_NAME___apk
```

A PC release ready to hand out is the `__GAME_NAME___package` target of a `windows-release` build;
on a Mac, of a `macos-release` build, which makes an `.app` that runs without the Vulkan SDK.

An Android release build is signed with your own upload key, kept outside this repository. Make it
once with `dream upload-key <folder>`, and set `DREAM_ANDROID_SIGNING` in the environment to the
`signing.properties` it writes, or to `debug` to try a release that Google Play won't take. See the
engine's `docs/guides/google-play.md`.

## The game's icon

Until you give it one, the game has DreamEngine's icon: replace it before a release. Put a square PNG of at least 1024x1024
beside `CMakeLists.txt`, and name it there:

```cmake
dream_add_game(__GAME_NAME__
    ICON icon.png
    ...
```

The build makes every size from it, for the Windows program, the Android app and Apple's `.app`, and
makes them again when the image changes. Draw to the edges, with no transparent parts, and keep the
subject inside the middle two thirds: phones cut the corners off, many to a circle.

## Releasing

The game's version is in `CMakeLists.txt`, as `project(__GAME_NAME__ VERSION ...)`. A release is a
tag: pushing `v1.4.2` runs `.github/workflows/release.yml`, which builds the Windows and Android
releases at version 1.4.2 and publishes them as a draft of this repository's GitHub release, with
their symbols apart, which read the game's crash reports; publish the draft on GitHub once it looks
right. "Run workflow" on the Actions tab makes a dry run, which keeps the files with the run for
five days and publishes nothing.

It runs on a self-hosted runner: register one of your machines in the repository's settings, under
Actions, with the labels `self-hosted` and `windows`, and set for it the environment variables of
Building above, `DREAM_ANDROID_SIGNING` among them. For Sentry, add a `SENTRY_AUTH_TOKEN` secret and `SENTRY_ORG` and `SENTRY_PROJECT`
variables, and the symbols are uploaded there too.

The same release can be made by hand, which the workflow does:

```powershell
cmake --preset windows-release -DDREAM_GAME_VERSION=1.4.2
cmake --build --preset windows-release --target __GAME_NAME___release
```

It lands in `build/windows-release/__GAME_NAME___release`.

## Editing the scene

The SDK's editor opens this project's scene, as `[editor]` in `dream.toml` says:

```powershell
& "$env:DREAM_ENGINE_SDK/editor/dream_editor.exe" .
```

Its Play button builds and starts the game, and while the game runs each save reaches it: the game
loads its scene again when the file changes. See the editor's section in the engine's README.

## Art and text

The game's art, such as models, textures, icons, music and sounds, is made by people, not by AI. The
crate and the ground this project starts with were made by a script: replace them before a release.

Text for players that AI wrote is a placeholder, and starts with `[PH]`, for placeholder, until a
person replaces it. This lists what is left:

```powershell
git grep -n -F "[PH]" -- . ":!README.md" ":!CLAUDE.md"
```

`CLAUDE.md` tells AI assistants these rules.

## What is where

| Path | Holds |
|---|---|
| `src/__GAME_NAME__.cpp` | The game's code |
| `dream.toml` | The window, the controls, and the modules each platform uses |
| `assets/scenes/main.toml` | The first scene |
| `assets/models/` | Models, with their textures in `textures/`, which the build cooks |
| `.github/workflows/release.yml` | The release workflow, run by a tag such as `v1.4.2` |
| `.github/actions/msvc-environment/` | What sets up Visual Studio's compiler for that workflow |
| `CLAUDE.md` | The rules AI assistants follow here |
| `vcpkg.json` | The engine's libraries, from the SDK's own `vcpkg.json`, and any of the game's own. When you move to another SDK, `dream update` brings it and `find_package` in step |

The engine's guides, in the SDK's `docs/guides/`, cover materials, lighting, sprites, particles,
animation and input.
