# 0090. Metal

- Status: Accepted
- Date: 2026-12-09

## Context

Macs and iPhones draw through MoltenVK ([ADR 0084](0084-macos-on-moltenvk.md),
[ADR 0088](0088-ios-on-moltenvk.md)), which turns each Vulkan call into Metal's. Step 1 of what
Phase 14 has left is the `metal` graphics module, on Metal itself: one layer less every frame, no
MoltenVK to package, and Metal's own tools for profiling. It must do what the other five graphics
APIs do, compute shaders and storage buffers included, and draw every sample's picture as they do.

What Metal asks for differently:

- **Shaders.** Slang writes the Metal Shading Language, and gives each resource the index of its
  DirectX register, which is the layout the DirectX backends bind
  ([ADR 0013](0013-directx-and-shader-formats.md), [ADR 0027](0027-render-targets.md)): register bn
  becomes buffer(n), tn texture(n), sn sampler(n). Storage buffers break that: a compute shader's
  un, and a draw's tn from t8 on, become buffer(n) too, so a compute shader's uniform block at b0
  and its storage buffer at u0 both land at buffer(0).
- **Compiling.** Xcode's Metal compiler is a separate download, the Metal Toolchain, which this
  Mac doesn't have, and which a game's build shouldn't need to make Mac and iPhone builds.
- **Compute group sizes.** Metal takes them at each dispatch, not from the shader.
- **Bindings.** Vertices are buffers too, in the same table as uniform blocks and storage buffers.

## Decision

- **A `metal` module**, in Objective-C++ with automatic reference counting, for macOS and iOS. Its
  shader suffix is `.msl`. It is listed in configurations by name, like the others; no sample's or
  template's default lists change yet.
- **Shaders go through `DreamMetalShader.cmake`**, which `dream_add_game` runs for the `metal`
  format: slangc writes the source and its reflection; every binding is checked against the
  engine's layout, so a misplaced one fails the build, as the DirectX backends refuse it when
  loading; storage buffers are moved to buffer(16 + slot), read or written; and a compute shader
  gets a first line with its group size, `// dream-metal threads x y z`, which the device reads.
- **The device compiles the source when loading it**, with fast math off, so that results match the
  other backends', as the OpenGL backends compile GLSL. Precompiled libraries can come once
  builds have the Metal Toolchain, such as in CI.
- **Bindings:** uniforms at buffer 0, push constants at 1, the per-draw block at 2, storage slots at
  16 to 19, instances at 29 and vertices at 30; texture slot n at texture n with sampler n, on both
  stages. A storage slot nothing is bound at gets a small empty buffer, since Metal's validation
  wants every buffer a shader declares, even one it doesn't read then.
- **Frames:** three in flight, each with its own vertex memory and blocks for constants and texture
  rows, reused once the GPU signals it is done with that frame. Each set of constants is copied
  once and bound by offset. A dynamic texture's rows are copied by the GPU, in order with the
  passes. Storage buffers are read as instances where they are, with no copy, unlike Direct3D 11.
- **Each dispatch has its own encoder**, so Metal makes later dispatches and draws wait for what it
  wrote, as the engine's compute contract says ([ADR 0064](0064-compute-shaders.md)).
- **GPU time** comes from each command buffer's start and end; memory from the device's allocated
  size and recommended working set; a captured frame is copied from the drawable once the GPU is
  done.
- **Checks.** Every sample with a Vulkan check gets a Metal one on Apple platforms, compared with
  the same reference picture: the six samples with their own `metal.toml`, and every feature
  sample through `FeatureSample.cmake`. Metal has no validation setting; `MTL_DEBUG_LAYER=1` in the
  environment turns its checks on.

## Consequences

- On an M1 Pro, every sample's Metal picture matches its reference, run under Metal's validation
  layer with nothing reported: the cube, the render demo, the arcade, the platformer, the
  top-down sample, Toppler playing every level, and the 13 feature samples: animation,
  characters, compute, environment, forest, GPU particles, input, lights, materials, particles,
  physics, shadows and the interface. The physics demo, which has no picture, runs to its end.
  The most any picture differs from Vulkan's reference is the render demo's 0.48% of pixels, under
  the 1% allowed.
- A test program, `dream_rhi_metal_tests`, draws into a Metal layer no window shows, so it needs
  no display: shaders, compressed textures, uniforms and push constants, render targets read in
  later passes, dynamic textures, instances a compute shader wrote, and GPU time.
- The module builds for iOS and the Simulator, with BC7 only from iOS 16.4, but hasn't drawn there
  yet. Its own steps follow: Metal on the iPhone 11 and in the Simulator, then `metal` listed
  before `vulkan` in every Mac and iPhone table, MoltenVK staying as the fallback, and packages
  carrying MoltenVK only for games that list `vulkan`.
- Shaders are compiled each time a game starts. How long that takes, and how Metal's frame times
  compare with MoltenVK's, are still to measure.
