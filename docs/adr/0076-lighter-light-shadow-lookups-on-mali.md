# 0076. Lighter light-shadow lookups on Mali GPUs

- Status: Accepted
- Date: 2026-12-05

## Context

With a spot or point light's shadow in view, lit surfaces are drawn with the `_light_shadows`
shaders, which cost a Redmi Note 10S (Mali-G76) about 16 ms a frame in the lights sample: 56 to
58 ms against 40 without (ADR 0063). Fewer shadow samples barely helped (ADR 0062). As before, the
Redmi reports no GPU time, so builds were compared by frame time, run alternately in one session.

### Probes

Builds whose lookup was cut down on purpose, with wrong pictures, measured against the full one:

| Lookup | Frame time |
|---|---|
| Full: the view's matrix and square read from the lights' texture | 56 to 58 ms |
| Only the square read, a made-up matrix | 47.9 ms |
| Nothing read, a fixed square and sample count | 44.4 ms |
| Returns 1 at once | 40.8 ms |

Reading the view looked like most of the cost. Working it out in the shader instead, from the
light's position, range and direction, as `core::look_at` and `core::perspective` make it, read one
texel instead of five, but saved only about 1.4 ms (54.4, 57.1, 56.1 against 57.2, 56.8, 58.0).

### What the Mali compiler showed

Arm's Mali Offline Compiler (`malioc --core Mali-G76`) reports, for each shader, its registers, how
much it keeps on the stack, and its cycles on each unit. Every lit shader uses all 64 registers at
half occupancy and spills to the stack, and the load/store unit's cycles follow the Redmi's frame
times across the probes above: 16.5 cycles for the lookup returning at once, 17.2 reading nothing,
20.5 reading the square, and 24.5 for the full lookup. The shader working out the view used no more
cycles of arithmetic, but spilled more (132 bytes against 104), so its loads stayed at 24.5.

Part of the stack was not spilling: an *alloca region* of 24 to 28 bytes, a copy of the light-index
texel, because the lights loop picks a light out with `packed[slot % 4]`. The Mali compiler keeps a
vector indexed by a variable in memory, and reading it back costs every light of every pixel.

## Decision

- The lights loop picks the light's index out of its texel with two selects, `lane < 2 ? xy : zw`
  and then `.x` or `.y`, instead of indexing it with a variable.
- A shadowed spot or point light's view is worked out in the shader. Its record in the lights'
  texture grows from four texels to five, the fifth being its square of the shadow map and the
  view's focal length; the header's fourth texel and the views region after the lights are gone,
  and the shadow sample count moves to `FrameUniforms::direction_to_light.w`. The shader rebuilds
  the view as the renderer made it: for a point light, the face along the axis the point lies
  furthest along, and its square among the light's six.

With both, `malioc` gives the `_light_shadows` shader 72 bytes of spill and 18.8 load/store cycles,
against 104 and 24.5; picking the index by selects with the old matrix reads gives 96 and 22.5. The
shaders without lights' shadows lose their alloca too.

## Measurements

The lights sample on the Redmi with Vulkan, alternating, three rounds each:

| | Before | View worked out | This step |
|---|---|---|---|
| The sample as it is, its four spots' and lantern's shadows on | 56.6, 56.2, 58.0 ms | 55.9, 54.8, 57.1 ms | 48.7, 48.6 ms |
| No spot or point light may cast a shadow | 39.6, 40.6, 40.3 ms | | 38.1, 37.9, 37.8 ms |

One round of this step's first row was lost to the phone being used during it. About 8 ms, 14%,
comes off frames with lights' shadows, and 2 ms off those without. The sample's picture, and the
shadows, render demo, environment, materials and characters samples', match their references on
every PC graphics backend and WARP. On the phones, against the build before, the lights sample's
picture is the same to the byte with Vulkan on the A52s (Adreno 642L) and the A57 (Xclipse 550), and
with OpenGL ES on the A52s differs in 9 of its 9.4 million color values, by at most 2.

## Consequences

- A shadowed light still costs a Mali phone about 10 ms in the lights sample, against 16 before.
  The rest is mostly the sun's cascades: `malioc` shows the lit shader without any sun shadows
  spilling nothing at all. Making the sun's lookup lighter is the next thing to measure.
- The renderer and the shader must make a light's view the same way; the forward renderer's tests
  check the shader's math, copied into C++, against `core::look_at` and `core::perspective`.
- `malioc` is now how shader changes for Mali are tried before a phone is: its load/store cycles
  tracked the Redmi's frame times in every build measured here.
