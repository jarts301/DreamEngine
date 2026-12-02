# 0061. Keeping lights' shadows while nothing changes

- Status: Accepted
- Date: 2026-12-01

## Context

Spot and point lights' shadows (ADR 0059, 0060) were drawn again every frame, even for a lamp in a
still room, and a point light draws its casters six times. The roadmap planned to keep them from
frame to frame while nothing in them moves. Before building it, the lights sample was measured on
two phones with its lantern's shadows drawn, read but never drawn, and off:

| | Drawn | Read, not drawn | Off |
|---|---|---|---|
| Galaxy A57 (Xclipse 550), GPU time | 10.43 ms | 10.17 ms | 9.58 ms |
| Redmi Note 10S (Mali-G76), frame time | 51.8 ms | 53.2 ms | 46.5 ms |

Drawing the six views cost the A57 0.26 ms and the Redmi nothing measurable; most of the cost is
every lit pixel reading the map. Keeping saves only the drawing: little in a sample with few
casters, more in scenes with many. It was built anyway, for those scenes and for rooms where
nothing else needs the shadow pass.

## Decision

### Clearing part of a depth target

A pass that keeps its depth target (`RenderTargets::clear_depth` empty) can't clear part of it. So
`PipelineDesc` gains `depth_compare`, `Less` as before or `Always`, on all five graphics backends,
and the renderer clears a square by drawing the screen triangle at the far plane, scissored to it,
with `shadow_clear.slang` and a pipeline that always writes depth.

### Which squares are drawn again

Each spot or point light given a shadow takes a slot of the map. A light keeps the slot it had when
its key, its kind, place, direction, reach and cone, is what that slot last held; others take the
slots left, empty ones first, and their squares start empty. Each view's square remembers a
signature of what it drew: FNV-1a over the casters its view sees, each one's buffers, the version
of it drawn (ADR 0032), its model matrix and what cuts it out. A view whose square is valid and
whose signature is the same is kept; a skinned caster in view has no signature, as its pose
changes every frame, so that view is drawn every frame. The first frame after the map is made, and
with `[renderer.shadows] keep_unchanged = false`, the whole map is cleared and drawn, as before.

The shadow pass then keeps the map, and clears and draws the sun's cascades, as the camera moves
every frame, and only the lights' views drawn again. A frame with no sun's shadows and nothing to
draw again skips the pass.

### Phones

Keeping makes a pass load the whole map instead of clearing it, which a tile-based GPU pays for in
memory traffic. With the moon's shadows on in the lights sample, keeping cost the Redmi about 0.9
ms a frame (52.8 against 51.9 ms) and the A57 0.08 ms. Indoors, with the moon's shadows off so the
pass could be skipped, it saved the Redmi 0.8 ms (44.1 against 44.9 ms) and the A57 0.05 ms of GPU
time (9.36 against 9.41 ms). So on phones, a frame that draws the sun's cascades anyway clears and
draws the whole map, as before; squares are kept only where that saves the pass or part of it.
PCs keep them beside the cascades too. Measured again with this and the moon's shadows on, the
Redmi took 52.2 ms kept against 53.1 ms drawn every frame, the same within the spread between
runs, and the A57 10.40 ms, as when drawn every frame.

### Checking

The lights sample's picture is the same to the pixel on PC with keeping on as before it, and its
checks keep the lights' squares from the second frame to the sixtieth. On the Redmi, its picture
with Vulkan and with OpenGL ES are identical, and indoors with keeping on and off. Renderer tests
check which views are kept as parts and lights move, that a frame with nothing to draw skips the
pass, and the setting. On the A57, indoors with keeping on and off, the pictures are identical.

## Consequences

- Still lights in rooms cost no drawing, and a scene full of casters saves it for every light that
  doesn't move. In the lights sample, with few casters, that is under a millisecond on the phones.
- The cost that remains is reading the maps, which keeping can't save: cheaper filtering on phones,
  fewer samples, is the next step for that.
- Every frame, each light's views hash the casters they see, on the CPU: a cull test and a few
  dozen bytes for each, against drawing them.
- Something that changes what a caster looks like without changing what the signature covers,
  such as a vertex buffer rewritten in place, keeps an old shadow until a light or the caster
  moves; `keep_unchanged = false` draws every frame.
