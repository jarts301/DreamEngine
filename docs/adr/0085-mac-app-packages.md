# 0085. Mac packages: an .app that carries MoltenVK

- Status: Accepted
- Date: 2026-12-08

## Context

[ADR 0084](0084-macos-on-moltenvk.md) got games running on a Mac, from the build folder, through
the Vulkan loader and MoltenVK that the Vulkan SDK installs in `/usr/local`. Players have no Vulkan
SDK. `<game>_package` made what it makes on Windows, a folder with the program and `assets.pak`,
which a Mac shows as a loose program in a folder rather than an application, and which found no
Vulkan driver on a Mac without the SDK.

A Mac application is an `.app` folder: `Contents/Info.plist` says what it is, `Contents/MacOS`
holds the program, `Contents/Resources` its files and `Contents/Frameworks` its libraries. SDL's
`SDL_GetBasePath` already returns `Contents/Resources` for a program inside one. Apple silicon runs
nothing unsigned, so even an app that is only copied to another Mac needs a signature, if only an
ad hoc one.

## Decision

On macOS, `<game>_package` makes `<game>_package/<display name>.app`, through
`cmake/DreamMacPackage.cmake`:

| File | What it is |
|---|---|
| `Contents/Info.plist` | `APPLICATION_ID` as the bundle identifier, with `_` made `-`, which Apple's identifiers don't allow; `DISPLAY_NAME`; the game's version (ADR 0048); macOS 13.3 as the minimum; the games category; Retina |
| `Contents/MacOS/<game>` | The program |
| `Contents/Resources/assets.pak` | The assets, and each bundle's `.pak` beside it (ADR 0047) |
| `Contents/Frameworks/libvulkan.1.dylib` | The Vulkan SDK's loader, when the game links the `vulkan` module |
| `Contents/Frameworks/libMoltenVK.dylib` | MoltenVK, from the same SDK |
| `Contents/Resources/vulkan/icd.d/MoltenVK_icd.json` | The driver manifest, naming the MoltenVK beside the loader |

- **Where the SDK is found:** `$VULKAN_SDK/lib`, then `/usr/local/lib`, where its installer puts it
  system-wide. Both libraries are universal (arm64 and x86-64). Packaging fails, saying where to get
  the SDK, when a game draws with Vulkan and they are missing. The validation layers are left out.
- **Loading them:** on macOS, the `vulkan` module first opens
  `@executable_path/../Frameworks/libvulkan.1.dylib` and hands it to volk; when there is none, as in
  the build folder, volk finds the system's loader as before. The loader would also load the drivers
  of a Vulkan SDK installed on the player's Mac, a second MoltenVK among them, so a packaged game
  sets `VK_DRIVER_FILES` to its own manifest, unless whoever runs it set that or `VK_ICD_FILENAMES`.
- **Signing:** the libraries, then the app, are signed ad hoc (`codesign --sign -`), and the
  signature checked. Signing with a Developer ID and notarizing, which a download from the web needs
  to open without Gatekeeper's warning, wait for the release step of Phase 14.
- **Symbols:** in release builds, which keep their debug information (ADR 0048), `dsymutil` gathers
  it into `<game>_symbols/<game>.dSYM`, and the program in the app is stripped of its debug map.
- **Releases:** `<game>_release` zips the app as `<game>-<version>-macos.zip`, and the `.dSYM` as
  `<game>-<version>-macos-symbols.zip`. On a Mac the zips are made with `ditto`, which keeps the
  symbolic links, permissions and extended attributes that an app's signature depends on.

## Consequences

- A Mac game is handed out as an `.app` that opens from Finder, on a Mac without the Vulkan SDK.
  Toppler's opens and plays with only its own loader and MoltenVK loaded, from its zip as from its
  build folder, and its signature holds once unzipped.
- MoltenVK's universal library, 11 MB, is most of the size: Toppler's release zip is 10 MB.
- Gatekeeper refuses the app when it was downloaded: until notarization, a player must open it
  with Finder's Open menu item, or remove its quarantine attribute.
- The program inside is arm64 only, as the `macos` presets build. Universal programs, and an
  icon, are the rest of the roadmap's first step.
