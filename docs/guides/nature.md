# Nature: plants and water

This guide explains how to cover the ground with thousands of plants, and how to have lakes, ponds and flooded
rooms with waves that things float on. The [nature](../../samples/nature) sample shows both. The design is in ADR
[0191](../adr/0191-crowds.md), [0192](../adr/0192-vegetation.md) and [0193](../adr/0193-water.md).

## Setting it up

List the modules in `dream.toml`. `mesh_simplifier` makes simpler versions of the plants for farther away, which
matters more here than anywhere else:

```toml
vegetation = ["instanced", "null"]
water = ["waves", "null"]
mesh_simplifier = ["meshoptimizer", "null"]

[lods]
levels = 3
reduction = 0.3
```

Create them in `on_start` before the scene loads:

```cpp
m_renderer.initialize(app);
m_vegetation.initialize(app);     // A runtime::Vegetation.
m_waters.initialize(app);         // A runtime::Waters. Each returns a result to check.
```

And update them each frame. `m_seconds` is the game's own time, so that waves stop when the game is paused:

```cpp
m_world->update_transforms();
m_vegetation.update(*m_world);
m_waters.update(*m_world, m_seconds);
m_world->update_transforms();     // Again, for what floats.
```

## Plants

A `plants` component covers an area around its entity with copies of one model:

```toml
[entities.grass.transform]
position = [0.0, 0.0, -10.0]

[entities.grass.plants]
model = "assets:/models/grass.glb"
size = [40.0, 40.0]
spacing = 0.4
ground = ["hills", "field"]
keep_off = ["path", "house"]
```

| Setting | Default | What it does |
|---|---|---|
| `model` | needed | The `.glb` model |
| `size` | `[20, 20]` | The area, in meters along X and Z |
| `spacing` | 1 | Meters from one plant to the next, on average |
| `ground` | none | The entities whose models the plants stand on. Without any, they stand level with their own entity |
| `keep_off` | none | Entities whose boxes stay free of plants |
| `scale` | `[0.8, 1.2]` | The smallest and the largest |
| `lift` | 0 | Meters over the ground, for a plant of scale 1 |
| `tilt` | 0 | 0 stands upright, as trees do; 1 square to the ground, as moss and stones do |
| `steepest` | 40 | None grows on what is steeper, in degrees |
| `lowest`, `highest` | -1000, 1000 | None grows lower or higher, such as under water |
| `bare` | 0 | How much of the area has none, from 0 to 1, in patches |
| `patch_size` | 6 | How wide those patches are, in meters |
| `shade` | 0.2 | How much darker the darkest plant is |
| `tint` | white | Multiplies the model's color |
| `seed` | 1 | Another number gives other plants |
| `reach` | 80 | How far from the camera they are drawn, in meters |
| `shadow_reach` | 25 | How far they cast shadows. 0 casts none. No shadow of the sun reaches further than `[renderer.shadows] distance`, 40 unless you set it |

- **Trees of two models** need the same area, spacing, scale, `bare`, `patch_size` and `seed` in both, and a
  `lift` for the leaves. They then stand in the same places.
- **Leaves that sway** take a [material shader](material-shaders.md) that reads the scene's wind, such as the samples'
  `sway`.
- **After changing a setting** while the game runs, call `Vegetation::grow_again`. `tint`, `reach` and
  `shadow_reach` change at once.
- **Plants are only drawn.** For trunks that stop a player, read `plants.grown->copies` and give them bodies.

### Models of plants

Make them light. A tuft of grass is best with 10 to 50 triangles, a bush with a few hundred and a tree with a
few thousand. Put the origin where the plant meets the ground, and use cut-out materials (`mask`) for leaves, not see-through
ones, which plants don't draw.

## Water

A `water` component is a level stretch of water around its entity:

```toml
[entities.lake.transform]
position = [0.0, 1.5, 0.0]

[entities.lake.water]
size = [60.0, 40.0]
round = true
clarity = 3.0
waves = 0.15
```

| Setting | Default | What it does |
|---|---|---|
| `size` | `[20, 20]` | In meters along X and Z |
| `round` | false | Fills the ellipse inside that size |
| `color` | `[0.02, 0.1, 0.11]` | What it looks like where it is deep. Keep it dark |
| `clarity` | 4 | How many meters one sees through it. 0.3 is mud, 15 a clear sea |
| `roughness` | 0.05 | More spreads what it mirrors |
| `waves` | 0.15 | From the lowest trough to the highest crest, in meters |
| `wave_length` | 6 | The longest wave's length, in meters |
| `direction` | `[1, 0, 0]` | Where the waves go, |
| `follows_wind` | true | unless the scene has a `wind`: then it goes that way, and the wind's strength multiplies `waves` |
| `refraction` | 1 | How much the waves bend what is seen through them |
| `foam` | 0.3 | How deep the water is where foam ends. 0 has none |

Let the ground go down under the water's edge, and make the water a little larger than the hole it fills. The shore
is then where they meet.

For blood, oil or a dark cellar, take a low `clarity`, `waves = 0.01` and `foam = 0.0`. With the `null` module, or `waves = 0.0`, it is as
still as a mirror.

It mirrors what is on the screen, and the sky or the [room's picture](baked-light.md) elsewhere.
`[renderer] water_reflections = false` leaves only those.

### Things that float

```toml
[entities.barrel.floats]
over = 0.1            # Meters its origin is over the water.
size = [0.8, 0.8]     # How wide and long it is.
```

It moves up and down and tilts, and your game may move it along and turn it. Leave it out for what physics
moves, and ask for the water's height instead. The editor shows the
water still, and floating things where the scene puts them:

```cpp
if (const auto spot = runtime::Waters::at(*m_world, position); spot && spot->depth > 0.0f) {
    // `depth` meters under water: swim, splash, or push up by it.
}
```

## What draws what

| | `forward_hd` | `forward`, `forward_plus` |
|---|---|---|
| Plants | All in reach; the graphics card chooses | The nearest 4,000, one by one |
| Water | Waves, the bottom, foam and reflections | A flat, see-through surface |

On phones, keep `reach` short and `spacing` wide.

## What it costs

Measured with the sample at 960 x 540 on an RTX 5080, where it looks at about 5,800 plants near enough to the view:

| | Vulkan | Direct3D 12 |
|---|---|---|
| The plants, with their shadows | 0.30 ms | 0.30 ms |
| The water | 0.10 ms | 0.32 ms |

Without simpler versions of the models, the plants took 1.6 ms, five times as long. Older cards take several times
as long for all of it; none has been measured yet.

If plants are slow, first look at how many triangles the model has, then lower `shadow_reach`, then `reach`. The
player's [graphics quality](pc-graphics.md#a-players-choice) lowers both by itself, with `crowd_reach_scale`.

The trees' `shadow_reach` was 45 when this was measured, and is 90 now.

## What it can't do yet

- Show the world from under water: the surface is there, but the game has to add the color and the fog.
- Water that flows, such as a river around stones, or rings where something falls in.
- Plants that bend where somebody walks.
- Plants painted by hand in the editor.
