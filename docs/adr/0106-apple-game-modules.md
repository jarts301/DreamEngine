# 0106. Game modules on Apple platforms

- Status: Accepted
- Date: 2026-12-12

## Context

[ADR 0093](0093-game-module-folders.md) let a game keep modules of its own, and on Android let a
module declare what its store SDK needs: libraries from Maven, Java code, resources and manifest
elements. Apple's store services, Game Center, StoreKit and iCloud, are system frameworks, so a
module for them needs other things:

- **Frameworks to link**, on Macs and iPhones alone, from a module whose other platforms have none.
- **Objective-C or Swift code.** Game Center has Objective-C interfaces, but StoreKit 2, which
  Apple's newer purchase APIs are, can only be called from Swift.
- **Info.plist keys**, such as the sentence App Tracking Transparency shows players.
- **Entitlements**, such as `com.apple.developer.game-center` or an iCloud container, which an
  iPhone checks against the app's provisioning profile.

Until now a module could link a framework through `LIBRARIES`, and the Metal module compiled
Objective-C++ by setting its own flags. Nothing else was possible: packages wrote their Info.plist
from the engine's keys alone, iPhones were signed with exactly the profile's entitlements, Macs
with none, and swiftc built for the Mac running it.

## Decision

- **`APPLE_FRAMEWORKS` in `dream_add_module`**, such as `GameKit StoreKit`, linked only on Macs and
  iPhones.
- **`.mm` sources are Objective-C++**, with automatic reference counting, and listing one for
  another platform is an error.
- **`.swift` sources are Swift.** A module enables the language itself, with
  `enable_language(Swift)` in its `CMakeLists.txt`, which `dream_add_module` checks. CMake can't
  enable a language from inside a function, and modules without Swift shouldn't need the compiler.
  `dream_link_modules` sets `CMAKE_Swift_COMPILER_TARGET` before adding module folders, to the
  game's platform and minimum version, such as `arm64-apple-ios16.3-simulator`. C++ calls Swift
  through functions marked `@_cdecl`, and the game links as C++; Swift's runtime is part of iOS and
  macOS at the versions the engine supports. The engine's C and C++ warning flags now apply to
  those languages alone.
- **Info.plist keys and entitlements come from a module's `ios` and `macos` folders**, beside its
  `android` one:

  | File | What it adds |
  |---|---|
  | `ios/info.plist`, `macos/info.plist` | Keys for the app's Info.plist |
  | `ios/entitlements.plist`, `macos/entitlements.plist` | Entitlements the app is signed with |

  Each is a whole property list holding a dictionary. `cmake/DreamApplePlist.cmake` merges a
  game's modules' fragments: dictionaries key by key, arrays as the union of their items, and
  anything else only where the modules agree. Two modules disagreeing, or a module changing a key
  the engine's packaging writes, such as `CFBundleIdentifier`, stops the build and names the file.
  It reads property lists through JSON with `plutil`, so fragments can't hold dates or data, which
  neither file needs.
- **On an iPhone, a module's entitlements take the place of the profile's** for the same keys, and
  the profile's others are kept. Each must be one the profile allows, or the build stops and says
  to turn the capability on for the app's identifier; otherwise the iPhone would refuse to
  install the app, without saying why. Fragments may use `$(AppIdentifierPrefix)`,
  `$(TeamIdentifierPrefix)` and `$(PRODUCT_BUNDLE_IDENTIFIER)`, as Xcode's do, filled in from the
  profile and the package; an unknown variable is an error.
- **Macs are signed ad hoc, with the modules' entitlements**, and have no team, so
  `$(PRODUCT_BUNDLE_IDENTIFIER)` is the only variable there. That allows the entitlements no
  profile restricts, such as the App Sandbox's; the rest need the signing that Phase 14's paid
  account brings.
- **The Simulator's apps carry no entitlements**, since it enforces none; the build says so.

## Consequences

- The hello game's test module has an Apple half: Objective-C++ reads a key its Info.plist
  fragment adds and calls Swift, and it declares an entitlement for each system. On a Mac,
  `dream_hello_game_module_package` builds its `.app`, then checks the key, the entitlement in its
  signature, and the line its program logs, which says `Swift answers 42`. `dream_apple_plist` tests
  the merging rules, conflicts and variables.
- On an iPhone 11, signed with a free team's profile, the same module's keychain group, written
  as `$(AppIdentifierPrefix)$(PRODUCT_BUNDLE_IDENTIFIER)`, was signed in place of the profile's
  wildcard, and the app installed and logged its Info.plist key and Swift's answer. Asking for
  `com.apple.developer.game-center`, which a free team's profile doesn't allow, stopped the build
  with the message above. In the Simulator the app ran the same, without entitlements.
- Toppler Valley, built from its own repository against the engine as an SDK, got Mac and iPhone
  presets and module tables, and its own module the same Apple half. Its Mac `.app` and its iPhone
  11 app carry the module's Info.plist key and entitlement, and log Swift's answer; on the
  iPhone it draws with Metal.
- Game Center, StoreKit and iCloud modules, Phase 15's next store step, can be written now; their
  entitlements need the paid Apple developer account, as their sandboxes do.
- Building for Macs also found three problems from earlier Phase 15 work, built on Windows: two
  parsed floats with `std::from_chars`, which Apple's library has only from macOS 26, and now
  use `core::parse_number` (ADR 0084); and the sprites-only renderer warned that `lowered`, which
  only the forward renderer calls, went unused. The display sample's check listed Metal first on
  Macs, which SDL's dummy video driver can't draw with; it now uses the `null` graphics backend
  everywhere, as its comment says.
