# 0088. iOS on MoltenVK

- Status: Accepted
- Date: 2026-12-08

## Context

Step 1 of Phase 14's iOS work brings games to iPhones and iPads with what runs on the Mac
([ADR 0084](0084-macos-on-moltenvk.md)): SDL3, which has a UIKit driver; miniaudio, which speaks
CoreAudio; and the `vulkan` module on MoltenVK. What iOS asks for differently:

- **No Vulkan loader.** Apps can't load libraries from outside their own package, and the Vulkan
  SDK ships MoltenVK for iOS as a static library, in `MoltenVK.xcframework`, with a slice for
  iPhones and one for the Simulator. A program links it, and calls it directly.
- **volk's names.** volk keeps every Vulkan function as a global variable with the function's own
  name, such as `vkCreateInstance`. MoltenVK, linked in, defines functions with those names, so
  the two can't be linked together as they are.
- **UIKit owns the start.** An iOS program's `main` must hand control to UIKit, which starts the
  game once the app has launched. SDL does that in `SDL_RunApp`.
- **Packages.** An iOS app is a flat `.app` folder, signed with a certificate and a provisioning
  profile from an Apple developer account to run on an iPhone, and handed out as an `.ipa`, the
  app inside a `Payload` folder, zipped. The Simulator takes an app signed ad hoc.
- **Cross-compiling.** As on Android, the build's own tools, such as the shader, model and atlas
  cookers, must be built for the Mac that runs the build, and `dream_pack` isn't built at all.

## Decision

- **Presets:** `ios-arm64-debug` and `ios-arm64-release` for iPhones and iPads, and
  `ios-simulator-debug` for the Simulator on Apple silicon, in the engine and the game template.
  They build with Ninja, as every other preset does, for iOS 16.3 and later: the iOS that matches
  macOS 13.3, the first whose C++ library formats floats ([ADR 0084](0084-macos-on-moltenvk.md)).
  Overlay triplets, `cmake/triplets/arm64-ios.cmake` and `arm64-ios-simulator.cmake`, build vcpkg's
  libraries for 16.3 too. vcpkg builds the cookers for the Mac, as their ports do for Android, and
  leaves out PortAudio, which iOS doesn't need.
- **Configurations:** every one has a `[modules.ios]` table, the macOS one's without OpenGL ES,
  which Apple deprecated.
- **The entry point:** on iOS, `main` calls `SDL_RunApp`, which starts UIKit and then the game. The
  game's working folder is its `Library/Application Support`, as Android's is its private files
  folder.
- **MoltenVK:** the `vulkan` module links the xcframework's slice for the build's SDK, found in
  `/usr/local/lib`, where the SDK's installer puts it, or through `VULKAN_SDK`, with the frameworks
  it uses. On iOS it defines `VOLK_NAMESPACE`, which puts volk's variables in a namespace of their
  own, and hands volk MoltenVK's own `vk_icdGetInstanceProcAddr`.
- **Audio:** miniaudio sets up the app's audio session through AVFoundation, so its implementation
  compiles as Objective-C++ on iOS.
- **Packages:** `<game>_package` makes `<game>_package/<display name>.app` through
  `cmake/DreamIosPackage.cmake`, and an `.ipa` beside it:

| File | What it is |
|---|---|
| `Info.plist` | The identifier, display name and version, as on the Mac; iOS 16.3; iPhone and iPad; `UILaunchScreen`, without which iOS shows the game at an old iPhone's size; Metal required; full screen, without the status bar; landscape and portrait |
| `<game>` | The program, MoltenVK linked in |
| `assets/` | The staged assets, as an APK carries them |
| `Assets.car` | `ICON`, compiled by Xcode's `actool` from one 1024x1024 image, without its alpha channel, which the App Store refuses |
| `embedded.mobileprovision` | The provisioning profile, for an iPhone |

- **Signing:** the Simulator's app is signed ad hoc. An iPhone's is signed with
  `DREAM_IOS_SIGNING_IDENTITY`, a certificate in the keychain, and the entitlements of
  `DREAM_IOS_PROVISIONING_PROFILE`, a `.mobileprovision` file, which both come from outside the
  repository: an environment variable or the command line. Without them it is signed ad hoc, with
  a warning, since no iPhone installs it. A free Apple ID's personal team, through Xcode, makes
  both for one's own devices.
- **Releases:** `<game>_release` gives `<game>-<version>-ios.ipa`, and the `.dSYM` apart, as on the
  Mac ([ADR 0085](0085-mac-app-packages.md)).

## Consequences

- Toppler runs in the Simulator (iPhone 16 Pro, iOS 18.1): MoltenVK on the Simulator's GPU, ASTC
  textures, filtered shadows, RmlUi at the phone's full resolution, touch, and Jolt, with miniaudio
  started, though the sound itself wasn't listened to. Its
  interface keeps clear of the Dynamic Island through the safe areas the platform reports, and it
  comes back where it was after going to the Home screen.
- Every engine library, sample and test builds for the Simulator and for iPhones. As on Android,
  the tests are built but not run.
- On an iPhone 11 (A13 GPU), signed with an Apple Development certificate and a profile that
  Xcode's automatic signing made for `org.dreamengine.toppler`, Toppler installs with `devicectl`
  and runs: MoltenVK on the A13, ASTC textures, shaders filtering shadows, as the A13 can't filter
  depth comparisons, and Jolt, miniaudio and RmlUi started, with nothing logged after start-up. It
  looks and plays as it does in the Simulator, by hand on the phone.
  Added on 2026-12-09, a day after the rest.
- Games aren't restricted to an orientation yet: Toppler is drawn in portrait on a phone, as its
  window is. [ADR 0089](0089-orientation-and-the-ios-lifecycle.md) adds the setting.
