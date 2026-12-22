# 0138. One icon for every platform, made for Windows and Android too

- Status: Accepted
- Date: 2026-12-21

## Context

`dream_add_game`'s `ICON`, one square PNG of at least 1024x1024, gave Macs' and iPhones' packages
their icon ([ADR 0086](0086-mac-icons-and-textures.md), [ADR 0088](0088-ios-on-moltenvk.md)). On
Windows and Android a game had the system's plain one, as Toppler Valley did when it reached Google
Play's internal testing.

- **Windows** reads a program's icon from its resources: an `.ico` with the image at several sizes.
  Explorer shows a program's first icon, and SDL gives the same one to the game's window, and so to
  the taskbar.
- **Android**, since version 8, draws **adaptive icons**: a background and a foreground layer, each
  108 units across, of which the launcher shows the middle 72 through a mask of its own shape, a
  circle on many phones. The rest is only seen while a launcher moves the layers. The template's
  oldest Android is 10.

Apple's packages are made on a Mac, with the system's `sips`. Windows and the Linux machines that
build for Android have no such tool that is always there.

## Decision

### One image

`ICON` stays one PNG, for every platform. Its subject belongs inside the **middle two thirds**, since
phones cut its corners off, and it should be opaque to its edges. On Android the whole image fills
the 72 units that launchers show, so it looks as it does elsewhere, cut to the mask; a square of two
thirds just fits in a circle. Its edge pixels repeat over the 18 units around, and white is behind an
image with transparent parts.

Separate foreground and background images were left out: they only add a slight movement between the
two in some launchers, and would be two more files to draw that no other platform reads.

### A tool of the engine's makes each size

`dream_icon_cook` (`tools/icon_cook`) needs only stb, as `dream_atlas_cook` does
([ADR 0052](0052-sprite-atlases.md)). It averages colors as light and gives transparent pixels no
weight, so edges don't darken.

- **Windows:** an `.ico` with 16, 20, 24, 32, 40, 48, 64, 96, 128 and 256 pixels, for each scale a
  display may have, compiled into the program beside its version's resource.
- **Android:** a resource folder with the adaptive icon `@mipmap/dream_icon` and its image for each
  density from `mdpi` to `xxxhdpi`, which Gradle takes as it takes modules' resources. There are no
  icons of the older kind, as no Android that the engine runs on would show them.

PC builds build the tool themselves. Android's take it from the `dream-icon-cook` vcpkg port, built
for the build machine. The `dream-atlas-cook` port, which every game's `vcpkg.json` already lists,
depends on it, so a game gets it with a new SDK and changes nothing.

The commands depend on the PNG, so a changed image makes the sizes, the program and the APK again.

### Checked when CMake configures

`dream_add_game` reads the PNG's header, on every platform, and stops with the reason when the file
is missing, isn't a PNG, isn't square or is smaller than 1024x1024. A changed image is checked again.

### The engine's icon where a game names none

A game without `ICON` has the engine's, `cmake/icons/dream_engine.png`, on every platform, Macs and
iPhones included. The project's owner provided it for this on 2026-12-21, for every sample, tool and
game made with the engine. A dedicated server's program has none.

An image is made once in a build, in `dream_icons` in the build folder, and shared by the games that
use it, since most use the engine's.

A build without the icon tool, which an old `vcpkg.json` changed by hand could cause, stops a game
that names an `ICON`, and gives any other the system's plain icon.

## Consequences

- A game that already names an `ICON`, for a Mac, gets it on Windows and Android with its next SDK.
- An image that Apple's tools took under a wrong name, such as a JPEG called `.png`, is now refused.
- Icons for Android's themed home screens, one flat color drawn for the purpose, aren't supported;
  they would need a second image.
- The store's own pictures, such as the 512x512 icon of a Google Play listing, are still uploaded by
  hand in the store's console.
- A game that names no `ICON` changes from the system's plain icon to the engine's with its next SDK,
  so a game should name its own before a release.
- The tests use plain squares that they make in the build folder, as art comes from a person.
