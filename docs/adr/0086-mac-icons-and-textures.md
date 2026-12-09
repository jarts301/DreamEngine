# 0086. Mac app icons, and ASTC textures on Apple GPUs

- Status: Accepted
- Date: 2026-12-08

## Context

[ADR 0085](0085-mac-app-packages.md) made Mac games into `.app` packages, which showed the
system's plain icon in Finder and the Dock: `dream_add_game` had no way to name one. A Mac app's
icon is an `.icns` file in `Contents/Resources`, holding the image at each size from 16x16 to
1024x1024, which `Info.plist` names as `CFBundleIconFile`. Apple's `iconutil` makes one from a
folder of PNGs at those sizes, and `sips` scales them; both come with macOS.

Textures had no Mac decision either. The default cooker, `ktx2_uastc`, stores UASTC, which the
`ktx` decoder transcodes to the first of BC7 and ASTC 4x4 the GPU reads. PCs' GPUs read only BC7,
and phones' only ASTC, so the order never mattered until Apple silicon, which reads both: Macs got
BC7. UASTC is made of ASTC 4x4 blocks, so it becomes ASTC unchanged, while BC7 is a re-encoding
that loses a little. Both take a byte a pixel. iPhones read only ASTC.

## Decision

- **Icons:** `dream_add_game` takes `ICON <png>`, a square PNG of at least 1024x1024. On macOS,
  `<game>_package` scales it to the ten sizes of an `.iconset`, makes `AppIcon.icns` with
  `iconutil`, and names it in `Info.plist`. Packaging fails, saying why, for an image that isn't
  square or is smaller. A game without `ICON` keeps the plain icon. The game template's
  `CMakeLists.txt` says how to add one.
- **Textures:** the `ktx` decoder tries ASTC 4x4 before BC7. Only GPUs that read both see a
  difference: Apple silicon Macs, through MoltenVK now and Metal later. No cooker of their own is
  needed: `ktx2_uastc` stays the default on macOS, and `ktx2_etc1s` remains the choice for smaller
  files, as on phones.

## Consequences

- A Mac game's `.app` shows its own icon. Finder draws it inside the rounded square of recent
  macOS versions, so art meant for Macs should follow Apple's icon grid; the same PNG serves until
  icons for other platforms come.
- Apple silicon Macs load cooked textures as ASTC 4x4, the exact UASTC data, which is also what
  iPhones will load. Intel Macs, PCs and phones load what they did.
- The 20 samples whose Vulkan checks compare a picture all still match their references on an
  M1 Pro, with ASTC textures.
