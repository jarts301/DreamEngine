# 0091. Metal first

- Status: Accepted
- Date: 2026-12-09

## Context

The `metal` module ([ADR 0090](0090-metal.md)) drew every sample on a Mac to its reference picture,
but no game chose it: every Mac and iPhone table listed `vulkan` first, through MoltenVK. Before
making it the first choice, it had to run on an iPhone and in the Simulator, and to compare well
with MoltenVK on the time that matters to players.

Measured on an M1 Pro, in release builds, with the render demo's check, three runs each:

| | `metal` | `vulkan` on MoltenVK |
|---|---|---|
| GPU time per frame, mean | 4.8 ms | 5.2 ms |
| The whole process's CPU use | 16% | 22% |
| The main thread's CPU work per frame, mean | 0.9 ms | 0.6 ms |
| Making the 41 pipelines, Metal's cache full | 4–6 ms | 60–75 ms |

MoltenVK's main thread looks lighter because it turns its commands into Metal's on a thread of its
own; across the process, Metal does less work. Skipping repeated bindings in the device made no
difference that could be measured, so it wasn't kept.

What did matter was compiling shaders. ADR 0090's device compiled each stage's Metal source as
games loaded it. Metal keeps what it compiles in a cache, so later starts are fast, but with the
cache empty, as at a game's first start and after a system update, the render demo's 37 shaders
took 3.4 to 3.7 s to compile, about 95 ms each. Xcode's Metal compiler, which compiles source at
build time, is a separate download, the Metal Toolchain.

## Decision

- **`metal` before `vulkan`** in the Mac and iPhone tables of every sample, the game template and
  the editor: `rhi = ["metal", "vulkan", "null"]`. MoltenVK stays as the fallback. The checks keep
  their own single backend.
- **MoltenVK is packaged only for games that list `vulkan`**, as it already was: on Macs the package
  step adds the loader and MoltenVK only when the game links the `vulkan` module, and on iOS
  MoltenVK comes in that module's own link line. A game that lists only `metal` ships neither.
- **Shaders are compiled into Metal libraries at build time** where the Metal Toolchain is
  installed. `DreamMetalShader.cmake` runs `xcrun -sdk <sdk> metal` on its Metal source, for the
  platform being built (`macosx`, `iphoneos` or `iphonesimulator`) and its oldest version, with
  fast math off as before. The file keeps its `.msl` suffix and a compute shader keeps its first
  line with its group size; the library follows. The device loads a library, which starts with
  `MTLB`, with `newLibraryWithData`. It still compiles source, which builds without the toolchain
  write; CMake says once, when configuring, that the toolchain isn't installed and how to install
  it. `DREAM_METAL_LIBRARIES=OFF` writes source on purpose.
- **Shader and pipeline creation are profiling zones** in the `metal` and `vulkan` modules, so
  traces show what loading costs.

## Consequences

- Toppler runs on Metal on an iPhone 11 and in the Simulator, from compiled libraries for each.
- With libraries, Toppler's Mac app starts in about 1.0 to 1.2 s with Metal's cache empty, against
  3.4 to 3.6 s compiling source; with the cache full, both start in about 0.27 s. What is left of a
  first start is Metal compiling the libraries for the GPU as pipelines are made, 0.7 to 0.9 s;
  binary archives made at build time could take that away later.
- Every sample's Metal check matches its reference picture with libraries, under Metal's
  validation, as it did with source.
- Building Mac and iPhone games now wants the Metal Toolchain, about 840 MB, installed with
  `xcodebuild -downloadComponent MetalToolchain`, and so will CI on Apple runners. Without it games
  still build and run, but start slowly the first time.
- The Vulkan SDK is still needed while games list `vulkan` as their fallback.
- Two problems Toppler showed on the iPhone 11 were fixed with it. iOS has no way for apps to
  quit, so a game whose loop ended left a black screen; the process now ends with the game, and
  Toppler hides Quit on iPhones as on Android. Menus sat against the top of a landscape phone,
  placed by offsets that assumed one height; they are now centered with `transform:
  translate(-50%, -50%)`, which the `rmlui` module now draws, applying RmlUi's transforms to the
  vertices it hands over, and which `markup` now reads, as translations only.
- iPhone start times weren't measured; an iPhone added to the rendering checks (Phase 14's next
  step) is where they will be.
