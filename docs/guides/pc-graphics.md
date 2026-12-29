# Graphics for PCs: the `forward_hd` renderer

`forward_hd` draws what `forward_plus` does, with up to 256 lights, and adds smooth edges, soft
darkness in creases, light that shows in the fog, decals, pictures that lights shine through, and
color grading. It is for PCs, Macs and consoles; phones keep `forward_plus` or `forward`, which draw
the same scenes without them. The [graphics_hd](../../samples/graphics_hd) sample shows it all, and
the design is in ADR [0163](../adr/0163-forward-hd-renderer.md), [0164](../adr/0164-light-in-fog.md),
[0165](../adr/0165-decals-and-light-patterns.md) and [0166](../adr/0166-color-grading.md).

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
volumetric_fog = true               # Whether light may show in the fog.
decals = true
```

The last two cost nothing until a scene has such fog or decals.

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

## Light in the fog

A scene's [fog](fog.md) shows the light in it once it has some `scattering`:

```toml
[entities.mist.fog]
color = [0.03, 0.04, 0.06]    # Dark, so that the lights stand out.
density = 0.07
scattering = 1.6              # 0, the default, shows none; 1 is about as thick fog would.
forwardness = 0.35            # 0 shows alike from all sides; near 1 mostly toward the light.
reach = 24.0                  # Meters from the camera. Past it, the fog is as without this.
```

- **Beams need shadows.** Give the light `casts_shadows = true`, or it shines through walls into the
  fog. The sun needs its own shadows on.
- **Keep `reach` as short as the place allows.** The same number of steps covers it, so a room's 15
  meters look finer than a valley's 200.
- **Dark fog and bright lamps** look like night. Fog as bright as the lamps hides their beams.
- A light that goes out leaves its glow for a moment, so prefer fading lights to flickering ones
  where the mist is thick.

## Decals

A `decal` lays a picture over whatever is in its box: stains, cracks, posters, puddles, footprints.

```toml
[entities.stain.transform]
position = [-2.0, 0.0, 2.3]
rotation = [-90.0, 0.0, 0.0]          # It points along -Z, as a camera does: here, down.

[entities.stain.decal]
texture = "assets:/textures/stain.png"
normal_texture = "assets:/decals/stain_n.png"
size = [2.6, 2.2, 0.4]                # Meters across, up, and in depth.
color = [1.0, 1.0, 1.0]               # Every setting is optional.
opacity = 1.0
roughness = 0.8                       # 0.05 for a puddle.
normal_scale = 1.0
fade_angle = 75.0
order = 0
```

- **The box is centered on the entity.** Make it just deep enough to reach the surface everywhere:
  a deep one also marks what stands in front.
- **Surfaces turned away** more than `fade_angle` from the picture get none, so a stain on the floor
  doesn't run up the wall.
- **`takes_decals = false`** in a `mesh` keeps them off it. Skinned models never take them.
- **`order`** says which lies on top where two meet.
- In code it is `runtime::Decal`. A bullet hole is an entity with a transform and a `Decal`, which
  the game removes when there are too many.

## Lights that shine through a picture

A spot light can have a picture, as a slide in a projector: blinds, leaves, bars, water.

```toml
[entities.lamp.spot_light]
intensity = 26.0
range = 14.0
outer_angle = 34.0
casts_shadows = true
pattern = "assets:/textures/blinds.png"
```

White lets all the light pass and black none, and colors tint it. Where the picture is see-through, no
light passes. The picture fills the square around the cone, so its corners are never seen, and turns
with the entity. In fog, it makes beams. It is copied at 256 x 256, so a larger one gains nothing.

## Color grading

A `color_grading` sets the mood of the whole view: cold, pale, warm, dark.

```toml
[entities.look.color_grading]
exposure = 0.4                # Every setting is optional. In stops: 1 is twice the light.
temperature = -0.2            # From -1, cold, to 1, warm.
tint = 0.0                    # From -1, green, to 1, magenta.
contrast = 1.2
saturation = 0.75             # 0 is black and white.
lift = [0.0, 0.004, 0.012]    # Added to the dark parts,
gamma = [1.0, 1.0, 1.0]       # the middle's power: above 1 is brighter,
gain = [1.0, 1.0, 1.0]        # and a factor on the bright parts.
table = "assets:/grading/night.png"
table_strength = 1.0
```

The interface keeps its colors. In code it is `runtime::ColorGrading`: to change the look from one
area to the next, move its numbers a little each frame.

**A table** is for what the numbers can't do. It is a PNG of N squares of N by N texels side by side,
such as 1024 x 32. In the one that changes nothing, red grows to the right in each square, green
downward, and blue from square to square. To make one:

1. Get such a neutral table; many image editors and grading tools save one, as a "LUT strip".
2. Take a screenshot of the game without a `color_grading`, and grade it in an image editor, by
   curves, balance and colors only. Blur, grain and local changes can't be kept in a table.
3. Do the same steps to the neutral table, and save it as a PNG without an embedded color profile.

## Where pictures go

| Picture | Folder | Why |
|---|---|---|
| A decal's `texture`, a light's `pattern` | `textures/`, as any | They are colors, which the build compresses |
| A decal's `normal_texture`, a grading `table` | Any other, such as `decals/` or `grading/` | They hold numbers, which are read as they are. From a `textures` folder they don't load, and the error says so |

## A player's choice

[GraphicsQuality](../adr/0105-graphics-quality.md) handles ambient occlusion, anti-aliasing and light
in the fog: the low preset leaves the first and the last out, and `dream.toml` can say otherwise:

```toml
[quality.medium]
ambient_occlusion = true
temporal_anti_aliasing = true
volumetric_fog = false
```

They can only turn off what `[renderer]` has on. Without `GraphicsQuality`, set them with
`Renderer::backend()->set_quality`.

## What it costs

Measured in the sample at 3840 x 2160 with Vulkan, on an NVIDIA RTX 5080:

| Drawn with | GPU time a frame |
|---|---|
| `forward_hd`, with every effect off | 0.65 ms |
| and temporal anti-aliasing | 0.87 ms |
| and ambient occlusion instead | 1.11 ms |
| and both | 1.35 ms |
| and both, with light in the fog | 1.47 ms |
| and the lamp's picture too | 1.50 ms |
| and both, with the three decals | 1.44 ms |
| and both, with color grading, without a table | 1.37 ms |
| and all of them | 1.62 ms |

With its effects off, it costs about what `forward_plus` does: 0.41 ms to 0.39 ms, in the sample as it
was before it had fog and shadowed lamps. Ambient occlusion and anti-aliasing cost by the pixel, so
about a quarter of that at 1920 x 1080, whatever the scene holds. Light in the fog costs about the
same at any size, and more with more shadowed lamps. Decals cost by the pixels their boxes cover.
Older cards take many times longer, and none has been measured yet: run the sample there, whose log
says how long the card takes with each effect. A lower `render_scale` makes them cheaper. The first
pass draws every opaque part a second time, so it costs more in scenes with many parts.

## Problems and fixes

| Problem | Cause | Fix |
|---|---|---|
| No effect shows, and the log warns that the device can't draw what they need | The graphics card or driver lacks targets of half floats | Nothing to do: the scene is drawn as `forward_plus` draws it |
| No darkness in creases | The scene has no light from all around, or only sunlit places are in view | Give it an `environment`, or `ambient` in its `directional_light` |
| Dark halos around things | The radius is too large for the scene | Lower `ambient_occlusion_radius` |
| No beams in the fog | No `scattering`; the quality is low; or `color` is as bright as the lamps | Set `scattering`, and make the fog's `color` darker |
| Beams go through walls | The light casts no shadows, or more lights ask for them than get them | `casts_shadows = true`, and see `spot_lights` in [Lighting](lighting.md#shadows-from-spot-and-point-lights) |
| Beams look blocky | `reach` is long | Shorten it |
| A decal doesn't show | Its box doesn't reach the surface, or it points away from it | Turn the entity so that -Z points into the surface, and make `size`'s third number larger |
| An image "holds numbers, not colors" | A normal map or table lies in a `textures` folder | Move it to another folder |
| A trail behind something | It moves in a way that the renderer isn't told, as in a material shader | Move the entity instead, or lessen the movement |

## Limits

- Upscaling isn't there yet; it is next in
  [Phase 18](../roadmap.md#phase-18-third-person-games-in-rich-places).
- Blended surfaces, such as glass, neither get ambient occlusion nor give it, and take no decals.
- One fog and one color grading for the whole view, and no patches or drifting wisps in the fog.
- At most 1024 decals in view, and 16 pictures for spot lights at once. Point lights have none.
