# 0063. Lit shaders without lights' shadows, for frames that need none

- Status: Accepted
- Date: 2026-12-02

## Context

A shadowed point light cost a Redmi Note 10S (Mali-G76) several milliseconds a frame in the lights
sample, and fewer shadow samples barely helped (ADR 0062). This step looked for where that time
goes. The Redmi reports no GPU time, and its frame time drifts by several milliseconds between
sessions, so single runs misled: the same build measured from 46.5 to 49.5 ms on different days.
Every result below compares builds run alternately, three or four times each, in one session.

### What was measured

With the lantern's shadow off, then drawn but its lookup returning at once, then looked up but not
drawn, then both: about 49.7, 54.3, 57.7 and 58 to 60 ms. Both halves cost, and overlap.

Two fixes followed, and both made the Redmi slower:

- **Viewports.** The shadow map's squares are drawn with a scissor, so a view's casters outside it
  are rasterized across the map and cut off. Drawing each square through a viewport clips them
  instead. Added to the graphics interface and every backend, it measured 4.7 ms slower with the
  lantern's shadow off.
- **Point lights' views worked out in the shader**, from the direction to the light, instead of
  read as five texels each. With the lantern's shadow off, where that code never runs, this build
  was 6 ms slower than without it, in every round.

That last result explained both: the viewport build carried the same shader. On the Mali, code in
the lights loop costs every pixel even where it doesn't run, most likely as the registers it needs
leave fewer pixels in flight; the lights sample's 240-light loop is where it shows. The same
measurement with the light-shadow code taken out of the shader altogether: 40.9 against 49.4 ms,
8.5 ms faster. The A52s's Adreno 642L is far less sensitive: the lantern's whole shadow costs it
2.0 ms of GPU time (30.61 against 28.64 ms).

Both fixes were taken out again.

## Decision

`forward.slang` reads spot and point lights' shadows only with `DREAM_LIGHT_SHADOWS` defined, which
four new files define: `forward_light_shadows.slang` and its masked, skinned, and masked skinned
kinds. The renderer makes its lit pipelines from the files without it, and, when spot or point
lights may cast shadows at all (`spot_lights` or `point_lights` above 0), a second set from the
files with it. Each frame draws lit parts with the second set only when a light's shadow is in
view; the sun's shadows are in both.

## Measurements

The lights sample on the Redmi with Vulkan, step D's build (ADR 0062) against this one, alternating,
three rounds each:

| | Step D | With the variants |
|---|---|---|
| No spot or point light may cast a shadow (`spot_lights = 0`, `point_lights = 0`) | 46.3, 46.4, 48.1 ms | 40.1, 40.0, 40.7 ms |
| The sample as it is, its four spots' and lantern's shadows on | 56.3, 56.3, 57.9 ms | 56.2, 57.3, 56.7 ms |

About 6.7 ms, 14%, comes off frames with no light's shadow, and frames with them cost the same. The
sample's picture is the same to the pixel on the PC graphics backends, and on the Redmi with Vulkan
and OpenGL ES, against step D's.

## Consequences

- Scenes without a shadowed spot or point light in view no longer pay for the code that reads them.
- Frames with one in view pay as before: that cost remains, and is mostly the shader's size on
  Mali GPUs. Shrinking what the lights loop holds, such as reading lights' shadows after the loop
  instead of inside it, is the next thing to measure. (ADR 0076 made them lighter: reading lights'
  shadows after the loop was slower, and what helped was a light index the compiler had kept in
  memory, and the lights' views worked out in the shader.)
- Twelve more pipelines are made where lights may cast shadows, and switching sets between frames
  costs nothing beyond binding them.
- On the Redmi, OpenGL ES with the timeline profiler ran at about one frame a second, so the
  measurements are with Vulkan; that is still to be looked into.
