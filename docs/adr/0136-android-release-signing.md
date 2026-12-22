# 0136. Android releases signed with an upload key kept outside every repository

- Status: Accepted
- Date: 2026-12-21

## Context

Release builds for Android were signed with the debug key, so that they could be installed for
testing (ADR 0007, ADR 0048). Google Play refuses that key, and the levels it accepts for
`targetSdk` rise every year: since August 2026, new apps and updates must target API 36, where the
template targeted 35. Issue #118 asks for signing from a keystore outside the repository, Play App
Signing, and `targetSdk` kept up to date.

A signing key can't be treated as other settings are. Whoever has it can publish as the game, and a
repository, even a private one, keeps every version of a file for good, on every machine that
cloned it.

## Decision

### Google holds the app's key; the game holds an upload key

With **Play App Signing**, which every new app on Google Play uses, Google signs what players
download with a key only Google has. The game's bundle is signed with an **upload key**, which only
proves who sent it. A lost or leaked upload key is replaced in the Play Console, and players notice
nothing; an app key kept at home, once lost, ends the game's updates.

### One setting, which names a file

`DREAM_ANDROID_SIGNING`, a CMake variable or else an environment variable, names a
`signing.properties` file outside the repository:

```properties
storeFile=upload.p12
storePassword=...
keyAlias=upload
```

`storeFile` is beside that file unless it is a whole path. `keyPassword` is only needed for older
keystores whose key has a password of its own. The build passes Gradle the file's **path**, so the
passwords are in no command line, CMake cache or log, and Gradle's own process reads them. The
environment variable is read each time CMake configures, so a release runner's build folder, kept
between runs, follows it.

### A release says what signs it

| Target of a release build | With the key | Without the setting | With `debug` |
|---|---|---|---|
| `<game>_apk` | Upload key | Debug key, for testing | Debug key |
| `<game>_aab`, `<game>_release` | Upload key | **Stops**, saying what to set | Debug key, for a dry run |

Before, a release signed with the debug key looked like any other until Google Play turned it away.
A key that is named but missing or incomplete stops every target. Debug builds don't use the
setting's key.

### `dream upload-key <folder>`

Makes the key with the JDK's `keytool`: a PKCS12 keystore with a 4096-bit RSA key valid for 30
years, a random password of 32 characters, the `signing.properties` that goes with them, and the
public certificate. The folder must be new, so that no key is ever replaced; it can't be inside a
git repository; and only the user who made it can read it. The password reaches `keytool` through
its environment and is never printed.

### Target API 36

`compileSdk` and `targetSdk` are 36; the Android Gradle plugin 8.10 supports it with build-tools
35.0.0, so neither changes. What targeting it changes on Android 16:

- **Back:** `KEYCODE_BACK` no longer reaches apps that use predictive back. The manifest already
  opts out, with `enableOnBackInvokedCallback="false"`, so Back stays an input. Android calls that
  opt-out temporary, so a later target will need the engine to use the new callback.
- **Orientation:** a tablet or an open foldable, 600 dp or wider, ignores the ways up an app
  allows, except for games. The manifest now says `appCategory="game"`.
- **Edge to edge** can no longer be refused. Nothing changes: the template never refused it, and it
  already applied at API 35.

Libraries already load on phones with 16 KB memory pages: the NDK, r30, aligns them to 16 KB.

## Rejected

- **Passwords as CMake or environment variables, one each**, as many guides show: they end up in
  caches, logs and process lists. A path tells nothing.
- **The keystore as a secret of the repository on GitHub**, decoded in the workflow: releases run on
  the developer's own machine, which has the key, so a second copy only adds a place to leak from.
- **Falling back to the debug key with a warning**: a warning in a long build log goes unread.

## Consequences

- A game that makes Android releases must set `DREAM_ANDROID_SIGNING`, or its release stops.
- An installed APK signed with the debug key must be uninstalled before one signed with another key
  installs, and so must one from Google Play, which has Google's signature.
- The Android SDK's platform 36 must be installed.
- `targetSdk` is raised again when Google Play's next deadline comes, each August.
- Toppler Valley 0.2.0, signed this way, was accepted by Google Play's internal testing on
  2026-12-21, and ran from there on a Galaxy A57 with Android 17. Tablets and foldables, where
  targeting API 36 changes orientation, were not checked.
