# 0109. Privacy on each platform: Apple's privacy manifests, crash reports in packaged apps, and HTTP on Linux

- Status: Accepted
- Date: 2026-12-13

## Context

[ADR 0108](0108-consent-and-analytics.md) made sending anything wait for the player's agreement.
Three gaps were left before games can ship with it:

- **Apple asks every app for a privacy manifest**, `PrivacyInfo.xcprivacy`. It lists the data the
  app collects and why, whether it tracks the player, and why it calls the APIs Apple asks a reason
  for, such as `stat` and `mach_absolute_time`. App Store Connect rejects iPhone apps whose code
  calls such an API without one. The engine's packages had none.
- **Crash reports were written relative to the folder the game was started from.** Finder starts
  a Mac app in `/`, which it can't write to, so a packaged Mac game had no crash reports at all, and
  nothing to upload. iPhones and Android phones already start the game in its own data folder
  (`runtime/entry/game_entry.cpp`).
- **Linux couldn't send HTTP requests**, so neither crash uploads nor analytics worked there.

## Decision

### Privacy manifests

- **Each Mac and iPhone package carries `PrivacyInfo.xcprivacy`**, in the `.app`'s
  `Contents/Resources` on a Mac and beside the program on an iPhone, before the app is signed.
- **It is merged from fragments**, each a privacy manifest of its own: the engine's,
  `cmake/apple/privacy.plist`, then each linked module's `apple/privacy.plist`, for both systems,
  and `macos/privacy.plist` or `ios/privacy.plist`, for one. Game modules add theirs the same way,
  as they add Info.plist keys ([ADR 0106](0106-apple-game-modules.md)).
- **Entries for the same API or data type become one**: the union of their reasons or purposes,
  and linked or tracking if any fragment says so. Tracking is on if any fragment turns it on, and
  the tracking domains are their union. A key a privacy manifest doesn't have stops the build, so a
  misspelt one isn't left for App Review to find.
- **What the engine declares**, found by reading what the libraries import:

  | Fragment | Declares | Why |
  |---|---|---|
  | The engine's | File timestamps, `C617.1`; system boot time, `35F9.1` | SDL, fmt, FreeType, KTX and miniaudio call `stat` and `fstat` on the game's own files; SDL, miniaudio and Box2D time it with `mach_absolute_time` |
  | `platform/sdl3`, Mac only | User defaults, `CA92.1` | SDL's Cocoa code keeps its own settings in `NSUserDefaults` |
  | `crash_upload/sentry`, `backtrace` | Crash data, not linked, not tracking, for app functionality | Reports, once the player allows it |
  | `analytics/posthog` | Product interaction and a device id, not linked, not tracking, for analytics | Events under the random id ADR 0108 makes for each game on each device |

  A game with neither service declares only the APIs. Ad networks, which track, declare it in
  their own modules, in the game.

### Crash reports in packaged Mac apps

- **A relative `[crash_report] directory` is in the player's data folder when the program runs
  from inside an `.app`**: `~/Library/Application Support/<app.organization>/<app.name>/`, the
  folder SDL gives the platform's `user:/` files. Elsewhere, as in the build folder, it stays
  relative to where the game is started, as before. Uploads read the same folder.
- **The log says where reports are kept**, at the start.

### HTTP on Linux

- **`Platform::post_http` uses the system's libcurl**, loaded with `dlopen` when the first request
  is sent, rather than linked. Games build without it, and run without it, only sending nothing and
  logging why. SteamOS and the desktop distributions have `libcurl.so.4`; `libcurl-gnutls.so.4`
  is tried next. Its functions are declared in the engine, with libcurl's numbers, which never
  change, so its headers aren't needed.
- **It behaves as the other platforms' clients**: HTTP and HTTPS only, certificates checked, the
  timeout for connecting and for each wait on the server, the answer up to 64 KB, and the
  `User-Agent` `DreamEngine`, which names no system or version.

## Consequences

- An iPhone or Mac game uploaded to App Store Connect has the manifest Apple asks for, and its
  App Store privacy answers can be read off it. A game that adds code calling another such API, or
  collecting other data, adds a fragment in one of its modules.
- The `privacy` sample has `dream_privacy_services`, with `posthog` and `sentry`. On a Mac, CTest
  packages it, reads its manifest, and starts it from `/`, as Finder does, to check where reports
  go. Packaged, it crashed on purpose, and the next start uploaded the report to a local stand-in
  for Sentry and moved it to `sent`, with the events sent to a stand-in for PostHog. The same was
  done in the iPhone Simulator, where the app's data folder holds the reports. Not yet done on an
  iPhone, which needs the paid account Phase 14 waits on.
- On Linux, the client was compiled and run in an Ubuntu 24.04 container, against a local server
  and example.com: headers, body, status and answer arrive, an unreachable server, a `file://`
  address and a missing libcurl fail with a message. Crash uploads and analytics from a whole
  Linux game weren't run.
- Windows still writes reports relative to where the game starts, which a game installed in
  Program Files can't write to. Steam starts games in their own folder, which can be written.
- Apple's manifest says what the engine's code does; whether a game's servers keep more, such as
  addresses, is for the game to declare in App Store Connect.
