# 0093. Game module folders

- Status: Accepted
- Date: 2026-12-09

## Context

[ADR 0083](0083-proprietary-sdks-in-game-modules.md) put store SDKs in games: a game writes its
store backends as ordinary modules, in folders of its own. Until now `dream_add_game` found a
backend only in the engine's `modules/<interface>/<backend>` folder
([ADR 0006](0006-module-system.md)), and on Android a module could bring only Java code and
permissions ([ADR 0043](0043-crash-uploads-and-texture-cookers.md)). A store SDK on Android also
needs its library from Maven, such as Play Billing, entries in the manifest, such as Play Games'
application ID in a `<meta-data>`, and often resources the entries point to.

## Decision

- **`dream_add_game(... MODULE_DIRS <folders...>)`** names a game's module folders, laid out as
  the engine's: `<folder>/<interface>/<backend>/CMakeLists.txt`, each calling `dream_add_module`.
  `dream_link_modules` takes the same argument. A backend that the game's `dream.toml` lists is
  looked for in those folders, in their order, then in the engine's.
- **A game's backend may not have the name of an engine's backend for the same interface.** That
  is an error, naming both, rather than an override, so a configuration always means one module.
  So is a backend missing from every folder; the message lists the ones each folder has.
- **A game's modules are built in its build folder**, under `game_modules/<interface>/<backend>`.
  Two games in one build may share a game module only if both find it in the same folder.
- **Android declarations, for engine and game modules alike:**

  | Where | What it adds to the APK |
  |---|---|
  | `ANDROID_PERMISSIONS` in `dream_add_module` (ADR 0043) | `<uses-permission>` elements |
  | `ANDROID_DEPENDENCIES` in `dream_add_module` | Libraries by their Maven coordinates, such as `com.android.billingclient:billing:7.1.1`, as `implementation` dependencies |
  | `android/java` (ADR 0043) | Java code |
  | `android/res` | Android resources, such as the strings a manifest entry points to |
  | `android/manifest.xml` | Elements put into `<manifest>`, such as `<uses-feature>` or `<queries>` |
  | `android/application.xml` | Elements put into `<application>`, such as `<meta-data>`, services or activities |

  The two XML files are fragments, without a root element. A game whose modules add nothing gets
  the template's manifest unchanged. Gradle downloads the dependencies from Google's and Maven
  Central's repositories, which the template already uses. Builds turn on AndroidX
  (`android.useAndroidX`), since Play Billing, Play Games and most other Android libraries use it,
  and Gradle refuses them without it.
- **Checked by the engine and by Toppler Valley.** The engine's `dream_hello_game_module` is the
  hello game with a `crash_upload` backend from `samples/hello_game/tests/modules`; its test runs it
  on PC, and on Android its APK carries the module's Java code, which calls an Android library from
  `ANDROID_DEPENDENCIES`, its resource and both manifest fragments. `dream_module_config_reader`
  checks the lookup's order and errors. Toppler Valley, from its private repository, builds a game
  module of its own on Windows and Android with an SDK installed from the engine.

## Consequences

- Games can write the store backends of ADR 0083 now; the interfaces themselves, with their `null`
  and `local` backends, are the next step of Phase 15.
- The same folders hold any module a game wants of its own, not only store ones: a renderer, an
  input device, a texture decoder.
- The Apple half of a game module, the frameworks it links, its Info.plist keys, entitlements and
  Objective-C or Swift code, waits for Phase 14 to resume, as it needs a Mac and an iPhone to
  check. A game module that links a framework can already do so with `LIBRARIES` in
  `dream_add_module`, as engine modules do.
- An Android library brings its own manifest entries and permissions, which Gradle's manifest
  merger adds; a game module needs to declare only what its own code needs.
