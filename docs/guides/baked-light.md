# Light for rooms

In a real room, light goes on from where it falls: a sunlit floor lights the ceiling, a red wall tints
what stands by it, and a lamp around the corner still shows. This is worked out beforehand, or *baked*, while you make
the level, and the game reads the result. It takes the place of the sky's light, which otherwise comes through
the walls. The [rooms](../../samples/rooms) sample shows it, and the design is in ADR
[0187](../adr/0187-baked-light.md) and [0188](../adr/0188-reflections-from-the-screen.md).

Only the `forward_hd` renderer draws it. Others draw the room as if it weren't there.

## Setting up

```toml
[modules.windows]
renderer = ["forward_hd", "forward_plus", "forward", "null"]
```

Put a `baked_light` in the middle of each room, in its scene:

```toml
[entities.hall.transform]
position = [0.0, 2.0, 0.0]            # The room's middle. It may be turned; its scale isn't used.

[entities.hall.baked_light]
map = "assets:/light/hall.light"      # The file that baking makes. The rest are optional.
size = [12.0, 4.0, 8.0]               # In meters, from wall to wall.
spacing = 1.0                         # From one point where light is kept to the next.
fade = 0.25                           # How far outside the box it still shows.
brightness = 1.0
reflections = true                    # Also keep a picture of the room, for smooth things to mirror,
reflection_from = [0.0, 0.0, 0.0]     # seen from here, from the room's middle.
```

- **`size` goes to the walls' inner sides.** Reflections are placed on that box.
- **`spacing`** of 1 suits most rooms, and 0.5 small ones with much in them. Half the spacing makes
  eight times the points. A room has at most 16,384.
- **`fade`** should be more than half as thick as the walls, so that two rooms meet in the doorway between
  them, and less than all of it. The light stays full for half of it, and then fades.
- **`reflection_from`** should be in the open, at about the height of the eyes, not inside of a pillar.
- **A room that isn't a box** can have several, side by side. Where they meet, they blend.

## Baking

**In the editor:** open the scene and press *Bake light* in the toolbar. It is there when the scene has a
`baked_light`. The status line says how far it is, and the files are written into the project's assets. The
editor itself shows the scene without this light: press *Play* to see it. It bakes the scene that is open, so
what a game puts together from several scenes needs a tool of the game's own.

**In code,** with `light_baker = ["path_traced", "null"]` listed for the platform:

```cpp
m_baking.initialize(app);              // A dream::runtime::LightBaking.

m_baking.start(*m_world);              // Goes on beside the game.
if (m_baking.update(*m_world)) {       // Each frame. True once, when the rooms have their light.
    m_baking.save("C:/MyGame/assets"); // The project's own folder, not the built copy.
}
```

A released game needs only the files, so leave `light_baker` out of it.

Bake again after moving a wall, a lamp or the sun. Nothing warns that a file is old.

## What counts

| In the light | Not in it |
|---|---|
| Models with a `mesh` that stand still | Characters and other skinned parts |
| Point and spot lights, the first `directional_light` | Bodies that move, by their `rigid_body_3d` |
| The `environment` or `sky`, or without one the sun's `ambient` | Glass and other blended materials |
| Materials that glow | Models with `casts_shadows = false` |

Turn `in_baked_light` off for what else moves, such as a door, or a lamp that the game switches or carries:

```toml
[entities.door.mesh]
model = "assets:/models/door.glb"
in_baked_light = false
```

Lamps and the sun still draw what they light directly, with their shadows, as the game runs. Only the light that goes on
from there is baked. So a baked lamp that goes out leaves the glow it gave the walls.

**What moves is lit by the room too,** from the points around it. It gives the room no light or shadow of its own.

## How finely it looks

```toml
[light_baking]
rays = 2048          # From each point. More have less noise, and take longer.
bounces = 4          # From wall to wall.
picture_rays = 256   # For each of the 32,768 pixels of a room's picture.
```

The sample's two rooms take 3 seconds with an optimized build on a Ryzen 9 9950X, and 29 with a debug build.
Slower processors take several times that. The time goes with `rays` and the number of points, and with the
picture's rays.

## Reflections from the screen

A room's picture has no people in it, and is seen from one place. For wet or polished floors, add what the screen
shows:

```toml
[renderer]
screen_reflections = true
screen_reflection_distance = 20.0    # How far a mirrored line is followed, in meters, from 1 to 1000.
```

It works outdoors too, without any `baked_light`. Smooth surfaces show it: a roughness below 0.25 in full, and
above 0.45 not at all. What the screen doesn't show comes from the room's picture, or the sky. Keep temporal
anti-aliasing on, which smooths its noise. It is off in the low quality preset, and
`screen_reflections` under `[quality.<preset>]` says otherwise.

## Cost

In the sample at 960 x 540 with Vulkan, on an NVIDIA RTX 5080:

| Drawn with | GPU time a frame |
|---|---|
| Neither | 0.19 ms |
| Baked light in two rooms | 0.25 ms |
| Reflections from the screen | 0.23 ms |
| Both | 0.29 ms |

Both cost by the pixel, so expect more in larger windows. No older card has been measured yet.

A room of 8 x 3.6 x 8 meters with a `spacing` of 0.8 and its picture takes about a megabyte, in the file and
on the graphics card. All loaded rooms share one texture, with space for four thousand rows of 4 KB:

```toml
[renderer]
baked_light_rows = 4096    # From 256 to 16384. A room takes 130 for its picture, and 9 for each 64 points.
```

The 16 nearest rooms in view are drawn with their light.

## When it looks wrong

| What you see | Why |
|---|---|
| No change at all | The renderer isn't `forward_hd`, or the file isn't there: the log says which |
| "Bake light" isn't in the editor | The scene has no `baked_light` |
| The room is black | It has no lamp, window or glowing material; or `size` puts the points inside the walls |
| A bright or blue line in a doorway | The two rooms' `fade`s don't meet: make them more than half as thick as the wall |
| Light comes through a wall | The wall has only one side, or is thinner than about a quarter of `spacing`. Give it thickness, or lower `spacing` |
| Blotches on the walls | Raise `rays` |
| Speckles in reflections | Raise `picture_rays` |
| A lamp that went out still lights the walls | It was baked. Set `in_baked_light = false` for it |
| A door's shadow stays when it opens | The same, for its `mesh` |
| Reflections are in the wrong place | `size` doesn't match the walls, or the room isn't a box |
| Reflections end at the screen's edge | What is off the screen isn't mirrored; there the room's picture shows |

## Limits

- Light changes only by baking again. A room has one light, for one time of day.
- Shadows finer than `spacing` are lost in the baked light. Ambient occlusion adds some back.
- A mirror shows a soft picture of the room: 256 x 128 for all sides.
- Blended surfaces are lit by the room, but aren't mirrored.
