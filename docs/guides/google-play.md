# Releasing on Google Play

How a game's Android releases are signed, kept safe and sent to Google Play. The reasons are in ADR
[0136](../adr/0136-android-release-signing.md).

## Two keys

- **The app signing key** signs what players install. With Play App Signing, Google makes it and
  keeps it, and you never see it.
- **The upload key** is yours. It signs the bundle you send, so Google Play knows it is from you. If
  you lose it or it leaks, you ask for another in the Play Console, and players notice nothing.

## Make the upload key

Once for each game, on the machine that builds its releases, in a folder outside every repository
and outside folders that sync to a cloud, such as OneDrive:

```powershell
dream upload-key C:\Keys\my_game
```

It needs a JDK, which Android builds need anyway. The folder is new, and only your account can read
it:

| File | Is |
|---|---|
| `upload.p12` | The key |
| `signing.properties` | Where the key is, and its password |
| `upload_certificate.pem` | The public half, which Google Play knows the key by. Not a secret |

Then:

- **Copy it somewhere safe**: the first two files, as attachments in a password manager, for one.
- **Never** commit them, send them in a chat or an email, or put them in a build's settings.

A key you already have works too. Write its `signing.properties` yourself, with forward slashes in
paths:

```properties
storeFile=C:/Keys/my_game/my_key.jks
storePassword=...
keyAlias=...
keyPassword=...
```

`keyPassword` can be left out when it is the same as the keystore's.

## Build a signed release

`DREAM_ANDROID_SIGNING` names the file, in the environment, or for one build folder:

```powershell
cmake --preset android-arm64-release -DDREAM_ANDROID_SIGNING=C:/Keys/my_game/signing.properties
```

```powershell
cmake --build --preset android-arm64-release --target my_game_release
```

CMake reads it when it configures, so configure again after changing it. `my_game_release`, and
`my_game_aab`, the bundle alone, stop when it isn't set. To try a release without a key, set it to
`debug`: the files install on a phone, but Google Play refuses them. `my_game_apk` uses the debug
key when nothing is set.

For the release workflow that `dream new` writes, set `DREAM_ANDROID_SIGNING` on the self-hosted
runner, as with its other variables, in the `.env` file of the runner's folder, and restart the
runner. The runner must run as the user who made the key: a runner installed as a service runs as
another account, which can't read the folder.

## Send it to Google Play

1. In the [Play Console](https://play.google.com/console), create the app.
2. Under **Test and release > Testing > Internal testing**, create a release. Leave Play App Signing
   as offered, with a key that Google generates.
3. Upload the bundle, the `.aab` in `my_game_release`. The key that signed this first bundle becomes
   the app's upload key.
4. Add testers, and install the game from the link the page gives them.

Each upload needs a higher version than the last: 1.4.3 after 1.4.2.

An APK you installed from the build must be uninstalled before the one from Google Play installs,
because their signatures differ; that deletes the game's saves on that phone.

**Services that check the signature**, such as Play Games sign-in, need the fingerprint of *Google's*
key, on the Play Console's app signing page, and the upload key's too for APKs you install yourself.

## What Google Play requires of the build

| Requirement | In DreamEngine |
|---|---|
| A bundle | `<game>_aab`, `<game>_release` |
| Target API 36, since August 2026 | The template targets 36. Google raises it each August, and the engine follows |
| An icon, for the app and the store page | The app's is made from the PNG that `dream_add_game`'s `ICON` names. The store page's, 512x512, is uploaded in the Play Console |
| 64-bit code | Only `arm64-v8a` is built |
| A way to delete an account, in the game and from a web page, if players can make one | A recovery code or a linked account may count as one. `OnlineServices::delete_player` deletes it in the game. The page is yours, and [Hosting](hosting.md#deleting-a-player-who-asks) says how to do what it asks |
| 16 KB memory pages | The NDK aligns libraries for them. A library a game adds, prebuilt, must be too |
