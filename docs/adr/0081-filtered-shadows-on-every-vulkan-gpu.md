# 0081. Filtered shadows on every Vulkan GPU

- Status: Accepted
- Date: 2026-12-07

## Context

Shadow maps are read with comparison samplers made with linear filtering: one lookup compares a
pixel's depth with the four nearest texels and blends the four results, which softens shadow edges
by a texel, and the filtered lookups of ADR 0062 and 0077, 9, 4 or 1 a pixel, build on that. The
Vulkan device kept shadow maps as `D32_SFLOAT` and asked for linear filtering only where the GPU
can filter that format; elsewhere it fell back to the nearest texel, and shadow edges came out in
hard steps.

Checking the 3D samples' pictures on three phones found exactly that on two of them, with Vulkan
only: every OpenGL ES driver filters comparisons, and so does the Mali-G76 with Vulkan. Asking the
two Vulkan drivers about each depth format:

| Format | Adreno 642L (Galaxy A52s) | Xclipse 550 (Galaxy A57) |
|---|---|---|
| `D32_SFLOAT` | depth target, sampled, not filtered | depth target, sampled, not filtered |
| `X8_D24_UNORM_PACK32` | filtered | not supported |
| `D24_UNORM_S8_UINT` | filtered | not supported |
| `D16_UNORM` | not filtered | not filtered |

So the Adreno filters 24-bit depth, and the Xclipse filters none.

## Decision

- **The Vulkan device picks the depth format of textures that are sampled**, the ones made as
  `TextureFormat::Depth32Float`: `D32_SFLOAT` where the GPU can render to it, sample it and filter
  it, else `X8_D24_UNORM_PACK32` where it can do all three, else `D32_SFLOAT`, unfiltered. Render
  targets, pipelines and render passes all ask the device for the format, so nothing else changes.
  The window's depth buffer, never sampled, keeps its own format.
- **`Device::filters_depth_compares()`**, true by default, is false only for a Vulkan device left
  with no filtered depth format. The comparison sampler is made with nearest filtering there, as
  before.
- **The forward shader filters where the device doesn't**: each comparison gathers the four
  nearest texels' results with `GatherCmp` and blends them by the pixel's place between the
  texels, as the hardware would. Elsewhere the same comparison is one `SampleCmpLevelZero`, as
  before.
- **Which one is fixed when the pipeline is made, by specialization constant 0**, which the
  Vulkan device sets for every fragment shader where it filters no depth format, so GPUs that
  filter compile the gather away. Only SPIR-V builds declare it: OpenGL and OpenGL ES, cross-
  compiled from SPIR-V, keep its default, and Direct3D and Metal get a plain constant, since
  Slang would make a specialization constant a global uniform there. Deciding by a uniform
  instead cost a Mali GPU about 26 ms a frame in the lights sample, below.
- **The log says which** the device chose: "Depth textures are 24-bit, which this GPU filters,
  unlike 32-bit float" on the Adreno, "This GPU can't filter depth comparisons; shaders filter
  shadows" on the Xclipse, and `SceneRenderer::describe()` adds "filtered by the shaders" there.

## Measurements

Every 3D sample that draws shadows, the materials, shadows, lights, render demo, forest and
characters samples, matches its reference on every PC graphics backend and WARP; the PC's GPU
filters `D32_SFLOAT`, so it takes the same path as before.

Their pictures on the phones, debug builds, against main's:

- **Every OpenGL ES picture, and every picture on the Redmi Note 10S, is the same, byte for byte.**
- **With Vulkan on the A52s and the A57, shadow edges are now smooth**, and each picture is now
  nearly the same as the same phone's with OpenGL ES. Pixels that differ from it by more than 24
  in a channel, before and after:

| Sample | A52s before | A52s after | A57 before | A57 after |
|---|---|---|---|---|
| Materials | 1,585 | 547 | 1,177 | 12 |
| Shadows | 4,247 | 12 | 4,382 | 1 |
| Render demo | 1,767 | 1,026 | 824 | 1 |
| Forest | 670 | 70 | 775 | 25 |
| Lights | | 0 | 76 | 0 |
| Characters | | 5 | 885 | 1 |

  What still differs on the A52s is not shadows: the materials sample's lattice, whose lower edge
  differs between the two backends as it did before, and a spark in the render demo, caught at a
  different moment.

These pictures were taken with the shader deciding by a uniform, below; with the specialization
constant, as decided, the shadows, lights, render demo and characters samples on all three phones,
and the materials and forest samples on the A57, are the same again, byte for byte.

What the gather costs GPUs that never take it, on the Redmi's Mali-G76 with Vulkan, release
builds, the timeline profiler, 1,500 frames, alternating with main's shader in one session. The
shadows sample runs at the display's 60 Hz either way, so the lights sample was measured:

| Shader | Mean frame time, by round |
|---|---|
| Main's | 44.95, 71.07, 45.03, 45.07, 45.41, 45.01, 45.00 ms |
| Deciding by a uniform | 44.99, 70.75, 70.76, 70.74, 70.66, 70.83 ms |
| Main's | 45.05, 45.17, 45.01, 44.89 ms |
| Specialization constant, as decided | 45.37, 45.02, 45.05, 45.03 ms |

The first build, where a uniform chose the path, ran at about 71 ms in five rounds of six, where
main's did once in seven: about 26 ms more, for code that never ran, as ADR 0063 and 0077 found
with other code the forward shader carried. Malioc put the uniform build's fragment shader at
25.3 arithmetic cycles on its longest path for the Mali-G76, against main's 22.3. With the
constant, no difference.

## Consequences

- Shadows look the same on every GPU the engine has been checked on, with every backend.
- On Adreno GPUs with Vulkan, sampled depth textures, shadow maps and any a game makes as
  `Depth32Float`, are 24-bit: depth is a little coarser there, though no sample's shadows show
  it.
- On Xclipse GPUs with Vulkan, each shadow comparison is a gather and a few blends instead of one
  lookup, a cost not yet measured on the A57.
- The forward shader's SPIR-V carries both paths, and each Vulkan driver compiles only the one its
  GPU needs. The device sets specialization constant 0 alone, for every fragment shader, so one a
  game writes may read it the same way.
- Other shaders a game writes that compare depth on such a GPU get the nearest texel's result,
  unless they ask `filters_depth_compares()` and filter themselves.
