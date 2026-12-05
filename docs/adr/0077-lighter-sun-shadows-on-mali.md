# 0077. Lighter sun shadows on Mali GPUs

- Status: Accepted
- Date: 2026-12-05

## Context

After ADR 0076, Arm's Mali Offline Compiler showed the sun's shadow lookup as what still made the
lit shaders spill registers on a Mali-G76: without it, the shader without lights' shadows spilled
nothing. The lookup reads the cascade's matrix from the frame's uniforms by an index known only per
pixel, filters nine comparisons of the shadow map, and, over the last tenth of each cascade's range,
does all of it a second time for the next cascade and blends the two (ADR 0041).

As before, builds were compared on the Redmi Note 10S by frame time, alternating, three rounds in
one session, with the lights sample, whose moon casts the sun's cascaded shadows. "None" is with no
spot or point light allowed a shadow, which leaves the sun's lookup the only one.

### What was measured

Picking the cascade's matrix with constant indices, by branches or selects, took the compiler's
load/store cycles from 16 to 2 for the shader without lights' shadows, but the Redmi ran no faster
(38.0 against 37.9 ms, none). Unlike ADR 0076's light index, read once per light in a loop over up
to 240, the matrix is read once or twice a pixel.

What the lookup costs, and where:

| Build, none | Frame time |
|---|---|
| As it was | 37.9 ms |
| Four samples, or one | 36.2 ms |
| No blending: one cascade read, a seam where the next starts | 35.9 ms |
| Four samples, no blending | 34.6 ms |
| One sample, no blending | 33.9 ms |
| The same, with the map read at a fixed place, or not read at all | 33.8, 33.9 ms |
| No lookup | 31.9 ms |

Reading the shadow map costs nothing measurable; the code does, as with lights' shadows (ADR
0063): the second cascade's copy of the lookup, and the nine-sample filter.

Options that keep a smooth change from one cascade to the next:

| Build, none | Frame time |
|---|---|
| The sample count read from the uniforms, 4 | 36.8 ms |
| Each pixel in the blend band reads one cascade, the next more often the further in it is, by a fixed dither | 36.4 ms |
| Both | 36.0 ms |

## Decision

- Each pixel reads the sun's shadow from one cascade. Over the band where a cascade gives way, a
  fixed pattern across the screen, interleaved gradient noise, picks the next cascade for more of
  the pixels the further in they are, and past the last, full sunlight. With the band's soft
  filtered edges, the dither doesn't show.
- `[renderer.shadows] sun_samples`, 9, 4 or 1, sets how many filtered samples a pixel takes of the
  sun's shadow, as `light_samples` does for lights' (ADR 0062): 9 on PCs and 4 on phones. Both
  counts share the sun's direction's spare component in the frame's uniforms, the lights' count
  plus 16 times the sun's.

The renderer's description says the sun's count after the cascades.

## Measurements

The lights sample on the Redmi with Vulkan, main against this step, alternating:

| | Main | This step |
|---|---|---|
| The sample as it is, its four spots' and lantern's shadows on | 48.9, 48.5, 48.8 ms | 46.3, 46.3, 46.3 ms |
| No spot or point light may cast a shadow | 37.9, 37.9, 37.9 ms | 36.0, 36.1, 36.0 ms |

About 2 ms, 5%, comes off every frame that draws the sun's shadows on a Mali phone. On PCs, where
the count stays 9, only the dither changes the pictures: every sample's check passes on every PC
graphics backend and WARP. On the A52s and the Redmi, with Vulkan and OpenGL ES, the lights
sample's picture, under a faint moon, changes in at most 259 pixels by more than 6 levels, and in
none by more than 24. The shadows sample's, under a low bright sun, on the A52s with Vulkan,
changes in 15,359 pixels by more than 24, along shadow edges: with four samples, the fence's shadow
on the avenue shows its grid more sharply, where nine blurred it.

## Consequences

- Sun shadows on phones are filtered with four samples, so their edges are a little harder and
  fine casters' shadows sharper; games can set 9 back, or 1.
- The band where cascades meet is dithered rather than blended, everywhere; a game whose camera
  sits still on a cascade's edge, with hard shadow edges there, may see the pattern.
- Most of what the sun's shadows cost a Mali phone, about 4 ms in the lights sample, is the
  lookup's code, which half-precision math, the next Mali item, may make cheaper.
