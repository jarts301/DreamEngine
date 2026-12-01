# 0059. Shadows from spot lights

- Status: Accepted
- Date: 2026-12-01

## Context

Point and spot lights cast no shadows (ADR 0037): a lamp behind a wall lit its far side, and a
flashlight lit through crates. Spot lights come first, as the roadmap planned. A spot sees one cone,
so one perspective shadow map covers it, where a point light needs six. The renderer already draws
the sun's cascades into one shadow map, read through the one shadow slot (ADR 0027, 0029), and the
frame's uniform block is at its 512-byte limit (ADR 0041).

## Decision

### Asking for them

`SpotLight::casts_shadows`, `casts_shadows` in a scene's `spot_light`, is off by default, since
each spot that casts shadows draws the scene's casters again. `renderer::Light` carries it, and
point lights ignore it.

### One shadow map

The spot lights' maps share the sun's: below its cascades, a row of squares as wide as the
cascades, more rows if more squares are needed. The shader still reads one shadow texture through
the one comparison sampler, so no backend changes. `[renderer.shadows] spot_lights` is how many
squares there are, from 0 to 8, 4 by default; `spot_resolution` is each one's size, 0 picking 1024
on PCs and 512 on phones. On a PC the map grows from 4096 x 4096 to 4096 x 5120, and on a phone from
2048 x 2048 to 2048 x 2560. Without shadows, as on phones with less than 4 GB, there are none from
spot lights either. The cascades are now placed by the same layout, `ShadowAtlas`, which gives
every part its square in texels, and the shader finds a cascade's square from the cascades' size,
in `shadow_settings.z`, where a constant bias used to be.

### Choosing and drawing them

Of the lights in view, nearest first, the spots that cast shadows take the squares in turn; those
left over light without shadows, counted in `FrameStats::spot_shadows_dropped`. Each one's view is
a square perspective down its cone, slightly wider than its outer angle, out to its range. The
shadow pass, now drawn whenever the sun's shadows or a spot's are on, draws the casters into each
square with the same pipelines, scissored to it and culled against the spot's view.

### Reading them

The uniform block has no room, so each shadow's matrix, already squeezed into its square, goes into
the lights' texture, after the lights; its header's spare texel gives where the matrices start and
how the squares lie, and each light's last texel gives its shadow's number plus one and how far to
move a point along its normal for each meter from the light: one and a half texels of its square at
that distance. `forward.slang` looks a lit point up in its spot's square with the same nine
filtered comparisons as the sun, now shared as `filtered_shadow`, kept inside the square.

### The sample

The lights sample's four sweeping spots cast shadows, leaning further out so they cross the pillars;
its checks hold the moment each points at one, and each pillar's shadow stretches across the
ground. Its picture matches on the five PC graphics backends and WARP, and a Galaxy A57 (Xclipse
550) with Vulkan and a Redmi Note 10S (Mali-G76) with Vulkan and OpenGL ES draw it the same way,
the Redmi's two pictures identical.

## Consequences

- Spot lights no longer light through what stands in front of them.
- Measured in the lights sample at full screen with four shadowed spots against none: 0.28 ms more
  GPU time a frame on the A57 (8.56 against 8.29 ms), but 3.6 ms more frame time on the Redmi
  (50.4 against 46.8 ms), whose Mali reports no GPU time. Games choose which spots cast shadows, so
  phones keep the same limit; the guide says what they cost.
- The squares are in the map whether or not a spot uses them: 4 MB more on phones, 16 MB more on
  PCs, unless `spot_lights = 0`.
- Every shadowed spot draws its casters each frame, even when nothing in its cone moved. Keeping
  shadows that don't change, and point lights' shadows, are the next steps.
- Spots near the camera take the squares, which can make a distant spot's shadow appear or vanish
  as the camera moves past more than `spot_lights` of them.
