# Fog: haze, mist and depth

This guide explains how to add fog to a 3D scene: a haze over what is far, mist that lies in a
valley, or a glow around a low sun. The design is in [ADR 0146](../adr/0146-fog.md), and
[samples/fog](../../samples/fog) shows every kind here.

## In short

- A **`fog`** in the scene covers the models, the sky, particles and trails. Materials need nothing,
  the game's own [material shaders](material-shaders.md) included.
- `start` keeps what is near the camera clear.
- `falloff` makes it lie low.
- It hides where the world ends, so far models can be fewer and simpler.

## Adding it

```toml
[entities.mist.fog]
color = [0.75, 0.82, 0.9]     # Every setting is optional.
density = 0.03
start = 8.0
height = 0.0
falloff = 0.4
most = 0.9
sky = 0.5
sun_color = [0.3, 0.2, 0.1]
```

| Setting | Default | What it does |
|---|---|---|
| `color` | `[0.75, 0.82, 0.9]` | The color of thick fog. Like light, it may be brighter than 1 |
| `density` | 0.03 | How much it thickens with each meter. A thing `1 / density` meters past `start` is 63% hidden, and one three times as far 95% |
| `start` | 0 | Meters from the camera that stay clear |
| `height` | 0 | The height, in the world, where the density is as given |
| `falloff` | 0 | How fast it thins above `height`, and thickens below it: `1 / falloff` meters up, it is 37% as dense. 0 is the same at every height |
| `most` | 1 | The most it hides, from 0 to 1 |
| `sky` | 0.5 | How much of it covers the sky straight up. At the horizon it covers the sky as it does what is furthest away |
| `sun_color` | none | Added to the color when looking toward the sun |
| `scattering` | 0 | With `forward_hd`: how much of the lights' light shows in it, as beams and glows ([Graphics for PCs](pc-graphics.md#light-in-the-fog)) |
| `forwardness` | 0.4 | With `scattering`: 0 shows alike from all sides, near 1 mostly toward the light |
| `reach` | 64 | With `scattering` or `patchiness`: how many meters from the camera they show |
| `patchiness` | 0 | With `forward_hd`: how much it gathers in patches. 0 is even, and at 1 some places have none |
| `patch_size` | 6 | About how wide they are, in meters |
| `drift` | none | How they move, in meters each second |

The world's first `fog` is used. In code it is `runtime::Fog`, which a game can change at any time:

```cpp
auto& fog = world.registry().get<runtime::Fog>(world.find("mist"));
fog.density = 0.03f + 0.05f * storm;
```

Remove the component to have none. The first frame with fog makes the shaders' pipelines for it,
which took a Redmi Note 10S about 0.3 s in the sample, so a game that brings fog in later, such as
with the weather, does best to start with a very thin one while it loads: `density = 0.0001`.

## Mist that drifts, and fog in one place

These need the `forward_hd` renderer ([Graphics for PCs](pc-graphics.md)). The others draw the scene's
fog even, and no `fog_patch`. The [skies](../../samples/skies) sample shows both.

**Patches** make mist look alive:

```toml
[entities.mist.fog]
density = 0.06
falloff = 0.9        # Low over the ground.
patchiness = 0.9
patch_size = 7.0
drift = [0.5, 0.0, 0.15]
reach = 60.0
```

**A `fog_patch`** is fog around its entity, and turns, moves and scales with it:

```toml
[entities.hollow.fog_patch]   # Every setting is optional.
size = [8.0, 2.4, 6.0]        # In meters. Default [4, 2, 4].
round = true                  # A ball that fills the size, or a box.
color = [1.0, 1.0, 1.0]       # Over the color of the scene's fog.
glow = [0.0, 0.0, 0.0]        # The light it sends out by itself.
density = 0.7                 # Default 0.3.
edge = 0.6                    # How much of the way to its middle it thins out.
patchiness = 0.8              # As the fog's; default 0.
patch_size = 2.0
drift = [0.2, 0.05, 0.0]
```

- **A ghost or a wisp:** a small one with `patchiness = 1`, a `patch_size` of a third of its width, a
  `drift` upward and some `glow`. The game moves its entity.
- **Steam or poison in a room:** `round = false`, as large as the room.
- **Without fog around it:** it needs no `fog` in the scene. To light it with lamps, give the scene a
  `fog` with `density = 0` and some `scattering`.
- **It fades in and out** as the game changes its `density`.

At most 32 show at once, the nearest, and only within the scene's fog's `reach`, or 64 meters without
one. They drift by the time that material shaders read, so `Renderer::set_material_time` stops them in a
pause menu.

## Starting points

| Look | Settings |
|---|---|
| A haze over far hills | `density = 0.018`, `start = 12`, and a color like the sky's at the horizon |
| Mist in a valley | `density = 0.09`, `start = 9`, `falloff = 0.3`, `sky = 0`, and `height` at the valley's floor |
| A low sun in the mist | `density = 0.03`, a dark, cool `color`, and a warm, bright `sun_color` |

For a board the player must read, set `start` past the board's far side as the camera sees it, and
check it with the camera at its furthest.

## Checking

| You see | Likely cause | Fix |
|---|---|---|
| Everything is pale | It starts too near, or is too dense | Raise `start`, or lower `density` |
| Far models stand out against the sky | The fog is too thin to reach the sky's color there, or `color` is far from the sky's at the horizon | Raise `density`, or bring the colors together |
| The sky is a flat color | `sky` covers it all | Lower `sky` |
| Mist gets thick when the camera goes low | Below `height` it is denser than given | Lower `height` to the lowest ground |
| None at all | `density` or `most` is 0, `start` is past everything, or the renderer module is `sprites` or `null` | Change it |

## Cost

- A scene without fog costs what it did before there was any: fog has shaders of its own.
- In fog, each lit pixel takes 5 to 7% more arithmetic on Mali GPUs, by Arm's compiler. On a Galaxy
  A52s the sample's mist took about 0.6 ms of a 19.3 ms frame, and on a Redmi Note 10S about 2 ms of
  a 42 ms one.
- It costs the same whatever its settings, so `most = 0` or no component is the way to turn it off.

## Limits

- One fog for the whole scene. Patches of it, and fog in one place, need `forward_hd`. With other
  renderers, use soft [particles](particles.md).
- Light shows in it, as beams and glows, only with `forward_hd` on PCs
  ([Graphics for PCs](pc-graphics.md#light-in-the-fog)).
- Lamps and reflections aren't dimmed by the fog on their way to a surface.
- Debug lines, 2D sprites and the interface have none.
