# 0169. What the graphics card can do

- Status: Accepted
- Date: 2026-12-29

## Context

A game for PCs meets cards from ten years ago and from today. What a card lacks must be skipped, and
left out of the settings a player sees, while newer cards get all they can do. Until now, a renderer
asked `rhi::Device` for each format it needed, turned off what couldn't work and said so in the log,
where a settings menu can't read it.

## Decision

**`rhi::Device::features`** says what the card has beyond what every device does: its own memory, ray
tracing from any shader, and mesh shaders. The log says so at each start. `vulkan`, `directx12` and
`metal` ask the driver; `directx` knows the memory; OpenGL can't tell, and its games get none.

**`renderer::SceneRenderer::features`** says what the renderer in use can do on this device with this
project's settings: ambient occlusion, temporal anti-aliasing, light in fog and upscaling. A quality
that turns one off doesn't change it. A settings menu shows those and leaves out the rest.

A feature needing more than the baseline is asked for here first, and everything works without it.

## Alternatives

- **One list for both.** A card can have ray tracing while the renderer in use has no use for it, and
  a player must see only what changes the picture.
- **Choosing the quality by the card's memory.** The benchmark ([ADR 0105](0105-graphics-quality.md))
  measures speed, which memory doesn't tell. It may matter with textures loaded as they are needed,
  in step 5 of [Phase 18](../roadmap.md#phase-18-third-person-games-in-rich-places).

## Consequences

- No renderer traces rays or uses mesh shaders yet (`forward_hd` uses them since [ADR 0194](0194-mesh-shaders.md), and traces rays since [ADR 0201](0201-shadows-by-rays.md)). Those come in steps 5 and 7 of the phase, and
  ask here.
- The engine's own settings menu shows presets only, which suit every card, so nothing changes there.
