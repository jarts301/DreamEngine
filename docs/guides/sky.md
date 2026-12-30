# Skies: day, dusk and night

This guide explains how to have a sky that follows the sun, and lights the scene as it does. The
[skies](../../samples/skies) sample shows it, and the design is in
[ADR 0185](../adr/0185-skies.md). For a sky from a picture, see
[Environment lighting](environment.md).

## Setting it up

List the module in `dream.toml`:

```toml
sky = ["atmosphere", "null"]
```

Create it in `on_start` before the scene loads, and update it each frame after moving the sun:

```cpp
m_renderer.initialize(app);
m_skies.initialize(app);          // Both return a result to check.

m_skies.update(*m_world);         // In on_update.
```

Then the scene needs a sun and a `sky`, and no `environment`:

```toml
[entities.sun.directional_light]
direction = [0.2, -0.4, 1.0]
intensity = 1.5

[entities.above.sky]
haze = 1.0
```

It works with every 3D renderer, on phones too.

## Settings

| Setting | Default | What it does |
|---|---|---|
| `haze` | 1 | Dust and water in the air. 0 is none, 1 a clear day, 5 a milky one |
| `ground` | `[0.2, 0.19, 0.17]` | The color below the horizon, which also lights things from below |
| `altitude` | 0 | How high the scene is, in meters. Skies are darker on mountains |
| `brightness` | 1 | Of the sky, without the sun |
| `night` | black | What the sky is never darker than, such as `[0.0015, 0.002, 0.004]` |
| `sun_size` | 0.53 | How wide the sun's disc is, in degrees. The real one is 0.53; 1 to 2 looks larger than life, and 0 draws none |
| `sun_direction` | the light's | Which way the sun's light travels, when the `directional_light` isn't the sun |
| `tints_fog` | false | Gives the scene's [fog](fog.md) the colors of the horizon, so that the ground fades into the sky |

## Moving the sun

Turn the light. Everything else follows:

```cpp
const float angle = (hour - 6.0f) / 12.0f * core::k_pi;    // Up at 6, down at 18.
const core::Vec3 to_sun{0.35f, std::sin(angle), std::cos(angle)};
registry.get<runtime::DirectionalLight>(sun).direction = to_sun * -1.0f;
```

`Skies` sets the light's `color`: white when it is high, orange when low, and none below the horizon. The
light's `intensity` is yours, and the sky's strength goes with it. So don't lower it toward the evening:
the air does.

## Dusk and night

After sunset, a real sky is hundreds of times darker, and eyes get used to it. The screen doesn't, so
raise the exposure as the sun goes down, with a [`color_grading`](pc-graphics.md#color-grading) and
`forward_hd`, or raise the `sky`'s `brightness` with other renderers:

```cpp
grading.exposure = 3.0f * dark;    // From 0 to 3 stops, with `dark` from 0 to 1.
```

Give the sky a `night` color, or it ends up black.

**For moonlight,** the light is the moon's, and the sky needs to know where the sun is. Set `sun_direction`
to one that points up, and the light's color and direction yourself:

```toml
[entities.moon.directional_light]
direction = [-0.4, -1.0, 0.3]
color = [0.6, 0.7, 1.0]
intensity = 0.15

[entities.above.sky]
sun_direction = [0.0, 1.0, 0.3]
night = [0.02, 0.03, 0.06]
```

The sky's strength goes with the light's `intensity` here too.

## Cost

A world's first sky is made as the scene starts, and later ones on other threads, so the game goes on
meanwhile. They use at most about half of the processor's threads, and never more than seven. On a Ryzen 9
9950X a sky takes about 0.03 s in an optimized build and 0.3 s in a debug build, and several times
that on slow processors. The light's direction and color change at once, and the sky, its light and
its reflections follow when the new one is ready. A new one is made when the sun has moved by 0.2 degrees or the
air has changed, and only one at a time, so weather may change its haze slowly.

Drawing it costs what an `environment` from a file does.

## When it looks wrong

| What you see | Why |
|---|---|
| A gray sky | The `null` module is in use: `atmosphere` isn't listed for the platform |
| A black sky | The sun is below the horizon, and there is no `night` |
| No sky at all | `Skies::update` isn't called, or the camera sees only the scene |
| Everything is far too dark at dusk | The light's `intensity` is lowered as well; or raise the exposure |
| Two suns | The scene has an `environment` from a picture on another entity: remove it |
| The light's color can't be changed | `Skies` sets it. Give the sky a `sun_direction` to have it for yourself |
| The sky moves in steps | The sun moves too quickly for skies to keep up. Move it more slowly |

## Limits

- No clouds, stars or moon. They are pictures, which a person makes.
- One sky in a world.
- The horizon is soft. Put hills, trees or fog before it.
- In rooms, the sky's light comes through the walls. Lower `brightness` there, until
  [reflection probes](../roadmap.md#phase-18-third-person-games-in-rich-places) come.
