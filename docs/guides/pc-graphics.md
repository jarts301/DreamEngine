# Graphics for PCs: the `forward_hd` renderer

`forward_hd` draws what `forward_plus` does, with up to 256 lights, and adds smooth edges and soft
darkness in creases. It is for PCs, Macs and consoles; phones keep `forward_plus` or `forward`. The
[graphics_hd](../../samples/graphics_hd) sample shows it, and the design is in
[ADR 0163](../adr/0163-forward-hd-renderer.md).

## Setting up

List it first where the game runs on a PC. Nothing changes in the game's code, scenes or materials:

```toml
[modules.windows]
renderer = ["forward_hd", "forward_plus", "forward", "null"]

[modules.android]
renderer = ["forward_plus", "forward", "null"]

[renderer]
ambient_occlusion = true            # These are what it does without any of them.
ambient_occlusion_radius = 0.6      # In meters, from 0.01 to 10.
ambient_occlusion_strength = 1.0    # From 0, for none, to 4.
anti_aliasing = "temporal"          # Or "none".
```

## Ambient occlusion

Light from all around, the sky's or a scene's `ambient`, reaches less into a corner or under a crate.
Ambient occlusion finds such places from what is on screen, and darkens that light in them. It leaves
the sun's and lamps' light alone, so it shows most in the shade and indoors.

`ambient_occlusion_radius` is how far away something can be and still darken a point. Take about the
size of the creases that matter: 0.3 for a small room full of things, 1 or more for wide streets. A
material's own occlusion map still counts, for what is finer than that.

It can only see what is on screen, so the darkness beside something fades as that leaves the view.

## Temporal anti-aliasing

Each frame is drawn a fraction of a pixel off from the last, and the frames are added up, so that the
edges of models, holes in fences and thin wires become smooth. The renderer follows whatever moves:
entities, animated characters and the camera.

- **A camera that jumps** far starts over by itself. A cut to a view close by blends for a few
  frames.
- **What a material shader moves**, and particles, can blur a little when they move fast.
- **Screenshot tests** should move the game on by a fixed time each frame, as the sample's do.

## A player's choice

[GraphicsQuality](../adr/0105-graphics-quality.md) handles both: the low preset leaves ambient
occlusion out, and `dream.toml` can say otherwise:

```toml
[quality.medium]
ambient_occlusion = true
temporal_anti_aliasing = true
```

They can only turn off what `[renderer]` has on. Without `GraphicsQuality`, set them with
`Renderer::backend()->set_quality`.

## What it costs

Measured in the sample at 3840 x 2160 with Vulkan, on an NVIDIA RTX 5080:

| Drawn with | GPU time a frame |
|---|---|
| `forward_plus` | 0.39 ms |
| `forward_hd`, with both effects turned off by the quality | 0.41 ms |
| and temporal anti-aliasing | 0.65 ms |
| and ambient occlusion instead | 0.91 ms |
| and both | 1.15 ms |

The effects cost by the pixel, so about a quarter of that at 1920 x 1080, whatever the scene holds.
Older cards take many times longer, and none has been measured yet: run the sample there, whose log
says how long the card takes with each effect. A lower `render_scale` makes both cheaper. The first
pass draws every opaque part a second time, so it costs more in scenes with many parts.

## Problems and fixes

| Problem | Cause | Fix |
|---|---|---|
| Neither effect shows, and the log warns that the device can't draw what they need | The graphics card or driver lacks targets of half floats | Nothing to do: the scene is drawn as `forward_plus` draws it |
| No darkness in creases | The scene has no light from all around, or only sunlit places are in view | Give it an `environment`, or `ambient` in its `directional_light` |
| Dark halos around things | The radius is too large for the scene | Lower `ambient_occlusion_radius` |
| A trail behind something | It moves in a way that the renderer isn't told, as in a material shader | Move the entity instead, or lessen the movement |

## Limits

- Fog in volumes, decals, patterns in spot lights, color grading and upscaling aren't there yet; they
  are next in [Phase 18](../roadmap.md#phase-18-third-person-games-in-rich-places).
- Blended surfaces, such as glass, neither get ambient occlusion nor give it.
