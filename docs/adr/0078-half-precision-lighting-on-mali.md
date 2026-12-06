# 0078. Half-precision lighting math on Mali GPUs

- Status: Accepted
- Date: 2026-12-05

## Context

After ADR 0076 and 0077, the lit shaders' lighting math was the next item for Mali phones in the
roadmap. Mali GPUs do 16-bit float math at twice the rate of 32-bit, in half the registers, and the
lit shaders still spilled registers on a Mali-G76. Colors, directions between unit vectors and the
results of the lighting formulas need no more than 16 bits; positions, shadow map coordinates and
depths do.

In Vulkan and OpenGL ES a shader marks what may be computed at lower precision with
`RelaxedPrecision` in SPIR-V, `mediump` in GLSL ES; drivers that can't use it ignore it. Slang
2026.19, the engine's shader compiler, has no way to emit it: no `min16float`, no option, and its
`[RelaxedPrecision]` attribute is ignored. Its `half` is a true 16-bit float in SPIR-V, which needs
the `Float16` capability, which not every phone has, and changes the results everywhere, not only
where the driver chooses.

Relaxing every float in the shader, with `spirv-opt --relax-float-ops`, gave the upper bound on the
Redmi Note 10S, with the lights sample: 46.3 to 40.6 ms a frame with its lights' shadows, 36.0 to
33.0 ms with none. It isn't safe to ship: world positions, shadow map coordinates and depths lose
the precision they need.

## Decision

- Shaders write what may be computed at lower precision as `half`, `half3` and so on, and convert
  to `float` where full precision is needed. Direct3D's shader compilers, without 16-bit types
  turned on, compute `half` as `float`, so nothing changes there.
- A build-time tool, `dream_shader_relax` (`tools/shader_relax`), rewrites every SPIR-V shader the
  build compiles, right after slangc: each 16-bit float type becomes the 32-bit one, each value of
  such a type is marked `RelaxedPrecision`, conversions between the two become copies, half
  constants keep their values, and the `Float16` capability goes. A shader without halves is left
  unchanged. Vulkan reads the result; SPIRV-Cross writes the marks as `mediump` in the OpenGL ES
  shaders, and ignores them for desktop OpenGL.
- The tool refuses halves in a shader's inputs, outputs or resources: only values inside the
  shader may be relaxed.
- PC builds build the tool with the engine; builds that cross-compile, such as Android's, get it
  from the `dream-shader-relax` vcpkg port, as `dream_atlas_cook` (ADR 0052).
- The forward renderer's shader uses halves for the lighting math: colors, the normal and the
  directions to the camera and each light, the diffuse term's dot product, the Fresnel term, and
  the summed diffuse and specular light. Positions, light ranges, falloff and the shadow lookups
  stay 32-bit, and so do the specular distribution and visibility terms, which divide by small
  numbers, and the two cosines that matter only near 1: a spot's cone and a highlight's n·h. Light,
  before it is added, is clamped to 60,000, below the 16-bit maximum.

A first version computed the spot's cone from the half direction to the light. The A52s's Adreno,
which computes `mediump` in 16 bits, then speckled the cone's edge: its cosines span about 0.02
near 1, where a half's steps are 0.0005, and the pixels rounded differently. The Redmi's Mali-G76
showed no difference, so pictures from an Adreno phone are what show where 16 bits fall short.

A float copied from a relaxed value is marked relaxed too: it holds no more precision, and NVIDIA's
Vulkan shader compiler crashed on a relaxed multiply copied into an unrelaxed float.

## Measurements

Arm's Mali Offline Compiler, for the Mali-G76, on the lit shader with and without lights' shadows:
spilled bytes 72 and 80 before, 64 and 68 after; load/store cycles 11.8 and 16 before, 9 and 14
after. A first version with only colors as halves changed nothing measurable.

The lights sample on the Redmi with Vulkan, main against this step, alternating, three rounds:

| | Main | This step |
|---|---|---|
| The sample as it is, its four spots' and lantern's shadows on | 46.2, 46.3, 46.3 ms | 44.3, 44.2, 44.1 ms |
| No spot or point light may cast a shadow | 36.1, 36.2, 36.1 ms | 34.7, 34.7, 34.9 ms |

About 1.5 to 2 ms, 4%, comes off every lit frame on a Mali phone: about a third of what relaxing
everything would give. Keeping the cone and n·h 32-bit cost nothing measurable.

Every sample's check passes on every PC graphics backend and WARP. On the A52s, with Vulkan and OpenGL ES, the lights and materials samples'
pictures, and on the Redmi the lights sample's, differ from main's in no pixel by more than 6
levels.

## Consequences

- Shaders, the engine's and games', may use `half` for values that tolerate it, and Mali phones
  compute them faster; GPUs that ignore the marks compute them as before. A game's own SPIR-V
  shaders go through the tool as the engine's do.
- `half` may not be used in a shader's inputs, outputs, uniforms or storage buffers; the build
  fails with the tool's message.
- The rest of what relaxing everything would save is in the specular terms and the shadow lookups,
  which need care to make 16-bit safely.
