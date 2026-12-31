# 0191. Crowds: the graphics card chooses what it draws

- Status: Accepted
- Date: 2026-12-31

## Context

Models drawn many times share a draw ([ADR 0032](0032-instancing-and-lods.md)), but the processor still looks
at each copy, in every view: the camera's, and each part of the sun's shadow. That is fine for a few
thousand trees, and too slow for a meadow.

## Decision

**A `renderer::Crowd` is one model part and a buffer of copies,** 32 bytes each: place, scale, turn and shade.
They stay on the graphics card and never change. `CrowdCell`s group them by where they are, with a box each.

**`forward_hd` chooses in two steps.** The processor leaves out cells that are out of view or reach, tens of them. A
compute shader looks at each copy in the rest, leaves out what the view doesn't see, picks how simple the
model may be, and writes the instances that the usual shaders read. Then each version is one draw
([ADR 0190](0190-indirect-draws.md)). The camera's view, the sun's shadows and lamps' shadows each get their
own.

**Copies shrink away at the end of their reach** rather than vanish.

**Reach goes with the player's quality,** by `crowd_reach_scale`: half in the low preset, three quarters in the medium
one.

**Materials, the game's shaders and shadows work as for other models,** since the instances are the same.

## Alternatives

- **Leaving out what is hidden behind other things,** by last frame's depth. Worth it in streets and forests seen
  from the ground. It can come later in the same shader.
- **Everything drawn this way,** not only crowds. The scene's other parts are few, and a processor that knows
  them can sort and count them.

## Consequences

- A renderer whose `draws_crowds` is false gets the nearest 4,000 copies as ordinary models from the runtime.
- Decals don't show on crowds, and blended materials aren't drawn.
- At most 262,144 copies in a frame's views together. More are left out, with a warning.
- Copies stand still. Material shaders can bend them.
- The shader doesn't leave its loops early. With a `break`, one Vulkan driver lost copies in some views, and
  whole trees vanished. The `nature` sample checks two more views on Vulkan for that.
