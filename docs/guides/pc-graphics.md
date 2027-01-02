# Graphics for PCs: the `forward_hd` renderer

`forward_hd` draws what `forward_plus` does, with up to 256 lights, and adds smooth edges, soft
darkness in creases, light that shows in the fog, decals, pictures that lights shine through, color
grading, upscaling, for slower graphics cards, and pictures between frames, for fast screens. It is for PCs, Macs and consoles; phones keep `forward_plus` or `forward`, which draw
the same scenes without them. The [graphics_hd](../../samples/graphics_hd) sample shows it all, and
the design is in ADR [0163](../adr/0163-forward-hd-renderer.md), [0164](../adr/0164-light-in-fog.md),
[0165](../adr/0165-decals-and-light-patterns.md), [0166](../adr/0166-color-grading.md),
[0167](../adr/0167-upscaling.md) and [0204](../adr/0204-frame-generation.md).

## Setting up

List it first where the game runs on a PC. Nothing changes in the game's code, scenes or materials:

```toml
[modules.windows]
renderer = ["forward_hd", "forward_plus", "forward", "null"]
upscaler = ["temporal", "null"]     # Optional: see Upscaling below.
frame_generation = ["midway", "null"]   # Optional: see Frame generation below.

[modules.android]
renderer = ["forward_plus", "forward", "null"]

[renderer]
ambient_occlusion = true            # These are what it does without any of them.
ambient_occlusion_radius = 0.6      # In meters, from 0.01 to 10.
ambient_occlusion_strength = 1.0    # From 0, for none, to 4.
anti_aliasing = "temporal"          # Or "none".
volumetric_fog = true               # Whether light may show in the fog.
decals = true
screen_reflections = false          # Smooth floors that mirror what is on the screen.
water_reflections = true            # Whether water does.
mesh_shaders = true                 # For very detailed models: see below.
ray_traced_shadows = true           # Where rays can be traced: see Ray tracing below.
ray_traced_reflections = true
ray_traced_light = true
```

`volumetric_fog` and `decals` cost nothing until a scene has such fog or decals.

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

## Light for rooms, and reflections

A `baked_light` gives a room the light that goes from wall to wall in it, worked out while you make the level,
and `screen_reflections` mirrors what is on the screen in wet or polished surfaces. They have a guide of
their own: [Light for rooms](baked-light.md).

## Plants and water

A scene's `plants` are chosen by the graphics card itself, by the thousand, and its `water` has waves, shows its
bottom and mirrors its shores. They have a guide of their own: [Nature](nature.md).

## Very detailed models

Graphics cards since about 2019 have mesh shaders, which leave out the parts of a model that are out of view or
face away before working them out. List a `mesh_clusterer` to use them, with Vulkan or Direct3D 12:

```toml
[modules.windows]
mesh_clusterer = ["meshoptimizer", "null"]

[clusters]
min_triangles = 4000    # What it is without this. Smaller parts are drawn whole.
```

Nothing changes in models or scenes, and the picture is the same. Older cards, and the other graphics APIs, draw the
models whole. The log says at the start whether clusters are used.

- **Worth it from about 80,000 triangles a part.** On an RTX 5080, three hills of 330,000 triangles each took a third less
  time. Small models gain nothing.
- **Not for** characters, plants, glass, or parts with a material shader. Those, and shadows, are drawn as before.
- **Keep the `mesh_simplifier`** as well. Older cards need the simpler versions, and so do shadows and far models on
  every card.

ADR [0194](../adr/0194-mesh-shaders.md) has the design and the measurements.

## Ray tracing

Graphics cards since about 2018 can trace rays. With them, `forward_hd` finds:

- **Shadows** that are sharp where they start and softer farther on, as real ones.
- **Reflections** of everything around, also of what is behind the camera.
- **Light between surfaces:** a sunlit floor lights the ceiling, a red wall tints what stands by it, and closed corners are
  dark. It follows lamps that move and doors that open.

Ask for it in `dream.toml`, in both places:

```toml
[rhi]
ray_tracing = true

[modules.windows]
rhi = ["vulkan", "directx12", "directx", "opengl", "opengles", "null"]
ray_scene = ["hardware", "null"]

[renderer]
ray_traced_sun_size = 0.53      # How large the sun looks, in degrees, from 0 to 20. Larger is softer.
ray_traced_lamp_radius = 0.04   # In meters, from 0 to 10.
ray_traced_shadow_rays = 2      # From each pixel to each light, from 1 to 16. More have less noise.
ray_traced_reflection_roughness = 0.5   # Rougher surfaces than this, from 0.05 to 1, mirror by other ways.
ray_traced_light_rays = 2       # From each pixel, from 1 to 8. More have less noise, and cost more.
```

Nothing changes in scenes or models. It works with Vulkan and Direct3D 12. Older cards, and the other graphics APIs, draw as
before, and the log says "Ray tracing:" or why there is none. The [ray_tracing](../../samples/ray_tracing) sample has keys
that turn each of the three off and on.

- **The sun and the two nearest lamps** that cast shadows get rays. Other lamps keep their shadow maps.
- **Keep the shadow settings.** Plants and what a material shader moves still cast their shadows through maps, and so does
  everything onto water, glass and fog. With `shadow_resolution = 0`
  there are no shadows at all.
- **Plants and what a material shader moves** aren't in reflections yet. Water and glass aren't either, and themselves mirror what is
  on the screen.
- **Look at the scene with and without rays.** Cards without them show the light of an `environment` or of a [room](baked-light.md)
  evenly, and rays show how much of it really gets in. Both should suit the game: give dark places a lamp.
- **Keep temporal anti-aliasing on.** It takes out most of the noise.
- **The model around a lamp** should have `casts_shadows = false`, as for shadow maps, or its light stays inside.

ADR [0200](../adr/0200-ray-scenes.md), [0201](../adr/0201-shadows-by-rays.md) and
[0202](../adr/0202-reflections-and-light-by-rays.md) have the design and the measurements.

## Large textures

[Texture streaming](texture-streaming.md) keeps textures only as sharp as the camera sees them, so that rooms full of
large ones fit on cards with 4 GB.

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

The fog can also gather in patches that drift, and lie in single places: see
[Fog](fog.md#mist-that-drifts-and-fog-in-one-place).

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

## Upscaling

A slow graphics card draws a game much faster at fewer pixels. `render_scale` in a
[quality preset](#a-players-choice) draws the scene smaller than the window, and an `upscaler` makes
it larger again. The interface is always drawn at the window's full size.

```toml
[modules.windows]
upscaler = ["temporal", "null"]

[upscaler]
sharpness = 0.5        # From 0, soft, to 1. Without it, 0.5 with temporal and 0.8 with fsr.

[quality.low]
render_scale = 0.67    # Across and down: 1280 x 720 in a window of 1920 x 1080.
```

There are two, and a project lists one:

- **`temporal` adds up frames as it enlarges them**, in place of temporal anti-aliasing, so it shows
  detail that no single smaller frame has ([ADR 0203](../adr/0203-upscaling-over-frames.md)). Take this one unless it
  costs too much.
- **`fsr` is AMD's FidelityFX Super Resolution 1**, which enlarges each finished frame by itself, with sharp
  edges where stretching blurs them ([ADR 0167](../adr/0167-upscaling.md)). It costs the least.

| `render_scale` | Pixels drawn | With `temporal` | With `fsr` |
|---|---|---|---|
| 0.77 | 59% | Like full size | Close to full size |
| 0.67 | 45% | Close to full size | A little softer |
| 0.5 | 25% | Edges of moving things are a little rough | Thin things break up |

- **They work on every graphics card and API**, with `forward_hd` only. Other renderers stretch.
- **Keep temporal anti-aliasing on.** `temporal` only works with it, and `fsr` makes jagged edges
  larger too.
- **It goes well with rays**, which cost by the pixel: the `ray_tracing` sample's room takes a third
  of the time at half the size. Its key 5 compares them, and key 7 in `graphics_hd`.
- At a `render_scale` of 1 it does nothing and costs nothing.
- `Renderer::was_upscaled()` says whether it made the last frame.
- **Credits:** the shaders of `fsr` are AMD's, under the MIT license. Put the notice at the top of
  [fsr_enlarge.slang](../../modules/upscaler/fsr/shaders/fsr_enlarge.slang) with the game's other
  third-party licenses.

## Frame generation

A fast screen shows more pictures than the graphics card draws. Frame generation makes one between each
two frames, from how everything moved, so movement looks smoother. Ask for it in both places:

```toml
[rhi]
frame_pairs = true

[modules.windows]
rhi = ["vulkan", "directx12", "directx", "opengl", "opengles", "null"]
renderer = ["forward_hd", "forward", "null"]
frame_generation = ["midway", "null"]
```

- **It works with Vulkan, Direct3D 12 and Direct3D 11**, on graphics cards that can show a picture while
  they draw the next. The log says "Frame generation:" or why there is none, and nothing else changes then.
- **The game answers no sooner**, but about half a frame later. It suits a game that draws 50 frames a
  second or more by itself. Lower `render_scale` first, which makes it answer sooner.
- **Let the player turn it off.** Some feel the wait, in fights above all. The low preset has it off.
- **With vsync, the card draws one frame for two refreshes** at most: 60 a second on a screen of 120 Hz.
  `app.max_fps` counts drawn frames, not those shown.
- The interface is drawn over both pictures, so it stays sharp and never shows twice.
- `Renderer::was_generated()` says whether the last frame came after such a picture.
- Key 8 compares in the `graphics_hd` sample. `only_generated_frames = true` in `[renderer]` shows only
  the pictures between, with any graphics API, to see what they get wrong.

## Where pictures go

| Picture | Folder | Why |
|---|---|---|
| A decal's `texture`, a light's `pattern` | `textures/`, as any | They are colors, which the build compresses |
| A decal's `normal_texture`, a grading `table` | Any other, such as `decals/` or `grading/` | They hold numbers, which are read as they are. From a `textures` folder they don't load, and the error says so |

## A player's choice

[GraphicsQuality](../adr/0105-graphics-quality.md) handles ambient occlusion, anti-aliasing, light
in the fog, reflections from the screen, shadows, reflections and light by rays, and frame generation: the low preset leaves out all but anti-aliasing, and `dream.toml` can say otherwise:

```toml
[quality.medium]
ambient_occlusion = true
temporal_anti_aliasing = true
volumetric_fog = false
screen_reflections = false     # Of water too.
ray_traced_shadows = false     # Shadow maps in their place.
ray_traced_reflections = false
ray_traced_light = false       # The one that costs most.
frame_generation = false       # Smoother, but the game answers a little later.
crowd_reach_scale = 0.75       # How far plants are drawn, times their own reach.
```

They can only turn off what `[renderer]` has on. Without `GraphicsQuality`, set them with
`Renderer::backend()->set_quality`.

A settings menu with a switch for each effect shows only those that work, which the renderer says:

```cpp
const dream::renderer::Features can = m_renderer.backend()->features();
if (can.ambient_occlusion) {
    // Show its switch.
}
```

`app.device()->features()` says what the graphics card has: its own memory, ray tracing and mesh
shaders ([ADR 0169](../adr/0169-what-the-graphics-card-can-do.md)). `forward_hd` uses
the last two with Vulkan and Direct3D 12, where the project asks.
The log says it at each start.

## Shorter starts

The driver compiles each shader for the player's card, which takes time at the first start and can
show as a pause when something is first seen. To keep the result for the next run:

```toml
[rhi]
pipeline_cache = true
```

It works with Vulkan and Direct3D 12, and writes `cache/pipelines.spv` or `cache/pipelines.dxbc` in
the player's folder. Deleting it is safe. Many drivers keep the same by themselves, as NVIDIA's do, so compare the
times after "Started in" in the log ([ADR 0168](../adr/0168-pipeline-cache.md)).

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

Smaller scenes and the upscaler, with all effects on, measured on another day:

| Scene, in a window of 3840 x 2160 | GPU time a frame |
|---|---|
| Full size | 1.50 ms |
| `render_scale` 0.67, stretched | 0.83 ms |
| `render_scale` 0.67, with `fsr` | 0.97 ms |
| `render_scale` 0.5, with `fsr` | 0.72 ms |

And with both upscalers, on a third day, when full size took 2.15 ms:

| `render_scale` | `temporal` | `fsr` |
|---|---|---|
| 0.67 | 1.47 ms | 1.32 ms |
| 0.5 | 1.21 ms | 1.00 ms |

With its effects off, it costs about what `forward_plus` does: 0.41 ms to 0.39 ms, in the sample as it
was before it had fog and shadowed lamps. Ambient occlusion and anti-aliasing cost by the pixel, so
about a quarter of that at 1920 x 1080, whatever the scene holds. Light in the fog costs about the
same at any size, and more with more shadowed lamps. Decals cost by the pixels their boxes cover.
Older cards take many times longer, and none has been measured yet: run the sample there, whose log
says how long the card takes with each effect. A lower `render_scale` makes them cheaper. The first
pass draws every opaque part a second time, so it costs more in scenes with many parts.

Shadows by rays cost by the pixel too: 1.2 ms at 3840 x 2160 in their own sample, for the sun and two lamps
([ADR 0201](../adr/0201-shadows-by-rays.md)). Reflections add 0.7 to 2.1 ms to that, and light between surfaces 1.8 to 3.1 ms
([ADR 0202](../adr/0202-reflections-and-light-by-rays.md)). At 1920 x 1080 it is about a quarter.

A picture between two frames adds 0.3 to 0.5 ms to a frame at 3840 x 2160, whatever the scene holds.

## Problems and fixes

| Problem | Cause | Fix |
|---|---|---|
| The log says "No ray tracing" | The card can't, the graphics API is neither Vulkan nor Direct3D 12, or `[rhi] ray_tracing` isn't set | It says which. Shadow maps are drawn in the meantime |
| Grain in soft shadows | Few rays for a large light | Raise `ray_traced_shadow_rays`, or make the light smaller |
| Blotches that move on walls | Little light comes in, through a small gap | Raise `ray_traced_light_rays`, or put a lamp there |
| A character is missing in reflections | The game draws it with a material shader that moves it, or without a `vertex_count` | Use the standard material, or fill `MeshDraw::vertex_count` if the game makes its own draws |
| Places are darker with rays | No light gets there | Add a lamp, or raise `exposure` |
| No effect shows, and the log warns that the device can't draw what they need | The graphics card or driver lacks targets of half floats | Nothing to do: the scene is drawn as `forward_plus` draws it |
| No darkness in creases | The scene has no light from all around, or only sunlit places are in view | Give it an `environment`, or `ambient` in its `directional_light` |
| Dark halos around things | The radius is too large for the scene | Lower `ambient_occlusion_radius` |
| No beams in the fog | No `scattering`; the quality is low; or `color` is as bright as the lamps | Set `scattering`, and make the fog's `color` darker |
| Beams go through walls | The light casts no shadows, or more lights ask for them than get them | `casts_shadows = true`, and see `spot_lights` in [Lighting](lighting.md#shadows-from-spot-and-point-lights) |
| Beams look blocky | `reach` is long | Shorten it |
| A decal doesn't show | Its box doesn't reach the surface, or it points away from it | Turn the entity so that -Z points into the surface, and make `size`'s third number larger |
| An image "holds numbers, not colors" | A normal map or table lies in a `textures` folder | Move it to another folder |
| The picture is soft at a `render_scale` below 1 | No `upscaler` is listed, or another renderer is in use | List it, and look for "Upscaler:" in the log |
| Grain or bright rims at a low `render_scale` | Too much sharpening | Lower `sharpness` in `[upscaler]` |
| The picture is soft only with `temporal` listed | Temporal anti-aliasing is off, so there is nothing to add up | Turn it on, or list `fsr` |
| The log says "No frame generation" | `[rhi] frame_pairs` isn't set, the graphics API is OpenGL, or the card has one queue only | Set it, and list `vulkan` or `directx12` first |
| The build says "There is no dxcompiler.dll" | The Windows SDK is older than what Direct3D 12's rays and mesh shaders need | Install a newer one with the Visual Studio Installer |
| It isn't smoother with frame generation | The card already draws as many frames as the screen shows, or few enough that each picture stays for several refreshes | Turn it off in the first case; draw less in the second |
| A ghost beside something fast, with frame generation | It is a shadow or reflection, or moves in a way that the renderer isn't told | Lessen the movement, or move the entity |
| A trail behind something | It moves in a way that the renderer isn't told, as in a material shader | Move the entity instead, or lessen the movement |

## Limits

- NVIDIA's DLSS can only be a module in a game, as its SDK is proprietary. The `upscaler` interface
  gives one what it needs.
- Rays and mesh shaders work with Vulkan and Direct3D 12, and frame generation also with Direct3D 11,
  which has neither rays nor mesh shaders ([ADR 0205](../adr/0205-new-graphics-cards-with-direct3d.md)). Metal and OpenGL have none of the three.
- Upscaled reflections by rays are as coarse as the smaller scene, and textures that only a game's
  own shader reads are as soft.
- Blended surfaces, such as glass, neither get ambient occlusion nor give it, and take no decals.
- One color grading for the whole view.
- At most 1024 decals in view, and 16 pictures for spot lights at once. Point lights have none.
