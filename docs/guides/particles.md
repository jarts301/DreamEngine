# Particles: fire, smoke, sparks and other effects

This guide explains how to add particle effects to a DreamEngine game, what each setting does, and
how to make common effects look right. The design is in [ADR 0038](../adr/0038-particles.md).

## In short

- An **emitter** gives off **particles**: small squares that always face the camera, each living a
  short time, moving, and changing color, opacity and size as it ages.
- List `particles = ["gpu", "cpu", "null"]`, create a `runtime::Particles` in `on_start` after
  the renderer, and call its `update` every frame after `update_transforms`. Compute shaders move
  the particles where the device can run them, and the CPU elsewhere (see "On the GPU").
- Give an entity a `particle_emitter` in a scene file, or a `runtime::ParticleEmitter` in code. The
  emitter is placed and turned by its entity.
- Use `blend = "additive"` for things that glow (fire, sparks, magic) and the default `"alpha"` for
  things that hide what is behind them (smoke, dust).
- Particles are unlit, cast no shadows and don't collide. With `cpu`, at most 32,768 are drawn in
  a frame.

## Setting up

```toml
[modules.windows]
renderer = ["forward_plus", "forward", "null"]
particles = ["gpu", "cpu", "null"]

[modules.android]
renderer = ["forward_plus", "forward", "null"]
particles = ["gpu", "cpu", "null"]
```

| `particles` | What it does |
|---|---|
| `cpu` | Moves particles on the CPU, each blended batch sorted farthest first. A few thousand cost well under a millisecond on a phone. |
| `gpu` | Moves particles with compute shaders, for tens of thousands; blended ones aren't sorted. See "On the GPU". |
| `null` | Gives off nothing, for a server or a build without effects. Scenes still load. |

```cpp
class MyGame final : public runtime::Game {
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // After the renderer, which loads particle textures, and before loading scenes.
        if (auto ready = m_particles.initialize(app); !ready.has_value()) {
            return ready;
        }
        // ...load the world.
        m_world->update_transforms();
        m_particles.warm_up(*m_world, 2.0);   // Optional: fires already burning.
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        m_world->update_transforms();
        m_particles.update(*m_world, time.delta_seconds);
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    runtime::Renderer m_renderer;
    runtime::Particles m_particles;
    std::unique_ptr<runtime::World> m_world;
};
```

## Adding an emitter

In a scene file, every setting is optional:

```toml
[entities.torch.transform]
position = [0.0, 1.2, 0.0]

[entities.torch.particle_emitter]
blend = "additive"
shape = "cone"
radius = 0.1
rate = 50.0
lifetime = [0.4, 0.8]
speed = [0.5, 1.0]
size = [0.2, 0.3]
end_size = 0.3
start_color = [1.6, 0.6, 0.16]
end_color = [0.9, 0.12, 0.02]
end_alpha = 0.0
```

In code, the same settings are a `particles::EmitterDesc`, with angles in radians:

```cpp
const runtime::Entity torch = world.create_entity();
world.registry().get<runtime::Transform>(torch).position = core::Vec3{0.0f, 1.2f, 0.0f};
world.registry().emplace<runtime::ParticleEmitter>(torch, runtime::ParticleEmitter{
    .desc = {.rate = 50.0f,
             .shape = particles::EmitterShape::Cone,
             .extents = {0.1f, 0.0f, 0.0f},
             .lifetime = {0.4f, 0.8f},
             .speed = {0.5f, 1.0f},
             .size = {0.2f, 0.3f},
             .end_size = 0.3f,
             .start_color = {1.6f, 0.6f, 0.16f, 1.0f},
             .end_color = {0.9f, 0.12f, 0.02f, 0.0f}},
    .blend = renderer::ParticleBlend::Additive});
```

Change any of the `desc` settings while the game runs and the emitter starts again with them.
`emitting = false` stops new particles while those alive finish; `time_scale` slows, speeds or,
at 0, freezes an effect.

## The settings

| Setting | Default | What it does |
|---|---|---|
| `texture` | none | An image with straight alpha, multiplied by each particle's color. Without one, each particle is a soft round dot. Keep it in a `textures` folder so the build compresses it. |
| `blend` | `"alpha"` | `"alpha"` covers what is behind by the particle's opacity; `"additive"` adds its light and never darkens. |
| `emitting` | true | Whether new particles are born. |
| `time_scale` | 1 | How fast time passes for the effect. |
| `rate` | 10 | Particles born per second. |
| `burst` | 0 | Particles born at once when the emitter starts, and at the start of each cycle. |
| `duration` | 0 | Seconds per cycle; 0 runs forever. |
| `loop` | true | Start another cycle at the end of one. Off with a duration of 0: only the burst, for a one-off. |
| `max_particles` | 256 | The most alive at once, up to 65,536. None are born while there are this many. |
| `shape` | `"point"` | Where particles are born and which way they leave; see below. |
| `radius` | 0 | For `"sphere"` and `"cone"`. The same as `extents`' first value. |
| `extents` | [0, 0, 0] | For `"box"`: half its size along X, Y and Z. |
| `cone_angle` | 23 | For `"cone"`: degrees from the emitter's +Y axis that particles may leave at. |
| `lifetime` | 1 | Seconds each particle lives. |
| `speed` | 1 | Meters per second as it is born. |
| `size` | 0.1 | Meters across as it is born. |
| `end_size` | 1 | Its size is multiplied by this as it dies: above 1 grows, below 1 shrinks. |
| `rotation` | 0 | Degrees it starts turned by, around the view direction. |
| `spin` | 0 | Degrees per second it turns. |
| `start_color`, `start_alpha` | [1, 1, 1], 1 | Linear color and opacity as it is born. Colors above 1 glow brighter in HDR. |
| `end_color`, `end_alpha` | [1, 1, 1], 0 | As it dies. In between they mix evenly. |
| `color_over_life` | none | A curve of its color over its life, in place of `start_color` and `end_color`; see "Curves". |
| `alpha_over_life` | none | A curve of its opacity, in place of `start_alpha` and `end_alpha`. |
| `size_over_life` | none | A curve of its size, as a multiple of its size at birth, in place of `end_size`. |
| `speed_over_life` | none | A curve of how fast it moves, as a multiple of its speed. |
| `frame_columns`, `frame_rows` | 1, 1 | The texture as a grid of frames: a flipbook; see "Flipbooks". |
| `frame_count` | all | How many of the grid's frames are used, from the top left, row by row. |
| `frame_rate` | 0 | Frames a second, looping; 0 plays them once over the particle's life. |
| `random_start_frame` | false | Each particle starts at a frame of its own. |
| `trail_seconds` | 0 | A trail behind each particle, of where it was this long ago; see "Trails". 0 leaves none. |
| `trail_points` | 8 | How many points each trail keeps, from 2 to 32, evenly spaced over `trail_seconds`. |
| `trail_width` | 0 | How wide a trail is at its particle, narrowing to its end; 0 takes the particle's size. |
| `gravity` | [0, 0, 0] | Acceleration in meters per second squared: `[0, -9.8, 0]` falls, a small upward value rises like hot smoke. In the world's axes, or the emitter's with `local_space`. |
| `drag` | 0 | How quickly it slows: each second its speed is multiplied by e^-drag. 1 loses about two thirds a second. |
| `local_space` | false | Particles move with the emitter, as a jet's flame; otherwise they stay where they were born, as a trail of smoke behind a moving torch. |
| `seed` | 1 | Two emitters with the same settings and seed give the same particles. Give neighbors different seeds. |

`lifetime`, `speed`, `size`, `rotation` and `spin` take one number, or `[min, max]` to pick each
particle's at random between them.

**Shapes:**

| Shape | Born | Leaving |
|---|---|---|
| `point` | At the emitter | Every way |
| `sphere` | Inside a ball of `radius` | Outward from its middle |
| `box` | Inside a box of half-size `extents` | Every way |
| `cone` | On a disc of `radius` across the emitter's XZ plane | Up its +Y axis, within `cone_angle` |

Turn the entity to point a cone: `rotation = [90.0, 0.0, 0.0]` sends it along +Z, sideways.

## Curves

`start_` and `end_` settings change evenly over a particle's life. A curve gives the value at
several moments instead, from 0, as the particle is born, to 1, as it dies, with straight lines
between them ([ADR 0054](../adr/0054-particle-curves.md)). Scene files can't nest lists, so a curve
is one flat list: a time and a value, then the next time and value. A color curve takes a time and
a color, four numbers a key:

```toml
[entities.flames.particle_emitter]
# time, red, green, blue: yellow at the base, orange, then deep red.
color_over_life = [0.0, 2.0, 1.2, 0.3,  0.35, 1.6, 0.5, 0.1,  1.0, 0.6, 0.08, 0.02]
# time, opacity: fading in quickly, holding, then fading out.
alpha_over_life = [0.0, 0.0,  0.1, 1.0,  0.7, 0.8,  1.0, 0.0]
# time, times its size at birth: widest a third of the way up, then narrowing to a tip.
size_over_life = [0.0, 0.7,  0.3, 1.0,  1.0, 0.3]
```

- Times go from 0 to 1, in order, with at most 8 keys a curve. Two keys at the same time make a
  sudden change.
- Before the first key, its value holds, and after the last.
- Values are 0 or more. Colors may go above 1, to glow.
- A curve replaces only what it gives: `color_over_life` the color but not the opacity, so
  `start_alpha` and `end_alpha` still apply without `alpha_over_life`.
- `speed_over_life` scales how far a particle moves each moment, on top of `drag` and `gravity`:
  `[0.0, 1.0, 0.2, 0.3]` shoots sparks out, then lets them drift.

## Flipbooks

A texture can hold an animation: frames of equal size in a grid, numbered from the top left, row
by row ([ADR 0055](../adr/0055-particle-flipbooks.md)). Each particle shows one frame at a time:

```toml
[entities.flames.particle_emitter]
texture = "assets:/textures/flame_sheet.png"   # 16 frames of a flickering flame, 4 x 4.
frame_columns = 4
frame_rows = 4
frame_rate = 12.0            # 12 frames a second, looping. 0 plays them once over its life.
random_start_frame = true    # So neighbors don't flicker in step.
blend = "additive"
```

- **Looping effects**, such as flames, smoke or a magic swirl, want a `frame_rate` and
  `random_start_frame`. Draw the last frame so it leads back into the first.
- **One-off effects**, such as an explosion or a splash, want no `frame_rate`: each particle
  plays the frames once, from its birth to its death, however long it lives.
- `frame_count` leaves out the grid's last frames, when the animation doesn't fill the grid.
- Make frames the same size and keep each drawing inside its frame, with a pixel or two of clear
  edge: the texture's smaller mip levels blend neighboring frames together at their borders.
- `tools/make_particle_textures.py` draws the particles sample's flame flipbook,
  `flame_sheet.png`.

## Trails

A trail is a ribbon facing the camera through where something has been
([ADR 0057](../adr/0057-trails.md)). There are two kinds.

**Particle trails** follow each particle of an emitter: sparks that streak, fireworks, magic.

```toml
[entities.sparks.particle_emitter]
trail_seconds = 0.12   # Where each spark was over the last 0.12 s,
trail_points = 6       # kept as 6 points.
trail_width = 0.05     # As wide at the spark, narrowing to nothing at the trail's end.
```

Each trail has its particle's color, fading out toward its end, and is drawn with the emitter's
`blend`. Keep them short and thin: a trail as wide as a big particle draws a smear, not a streak.

**Entity trails** follow any moving entity, such as a sword's tip, a comet or a rocket, with the
`trail` component:

```toml
[entities.comet.trail]
seconds = 0.7                  # How long a point lasts.
width = 0.16                   # At the entity,
end_width = 0.02               # and at the oldest point.
color = [0.6, 1.4, 3.0]        # The same; colors above 1 glow.
end_color = [0.6, 0.2, 1.5]
end_alpha = 0.0
min_distance = 0.03            # A new point once it has moved this far.
texture = "assets:/textures/streak.png"   # Optional: soft-edged without one.
blend = "additive"             # Or "alpha".
emitting = true                # Off, it adds no points, and the trail fades away.
```

- Particles::update keeps a trail's points, so a game whose entities move updates particles after
  moving them, then draws.
- An entity standing still adds no points, and its trail shortens as the old ones age away.
- A trail's texture runs along it, from its end (left of the image) to its entity (right), and
  across it from one edge to the other.
- The particles sample's explosion streaks, and its comet circles the crystal with a trail.

## Soft particles

Where a big particle crosses the ground or a wall, the surface cuts it along a hard line. Soft
particles fade out as they near what is behind them, so smoke, mist and dust meet the ground
smoothly ([ADR 0058](../adr/0058-soft-particles.md)):

```toml
[renderer]
soft_particles = 0.5   # Meters before a surface over which particles fade; 0 gives hard edges.
```

- They are on, at 0.5 m, on PCs, and off on phones: the extra pass cost a Mali-G76 2.3 ms a frame,
  against 0.17 ms on an Xclipse 550. Turn them on for a game that has the time on its phones.
- They need HDR, which is on by default. Trails keep hard edges.
- Fit the distance to the particles: about half the size of the biggest. Much more, and small
  particles near the ground fade away entirely.

## Effect files

An effect, such as a campfire of flames, sparks, smoke and a light, can live in a file of its own,
`.effect`, so every scene that needs it uses the same one, and changing the file changes them all
([ADR 0056](../adr/0056-particle-effect-files.md)):

```toml
# assets:/effects/campfire.effect
[emitters.flames]              # The settings of a `particle_emitter`, and its `position`,
blend = "additive"             # from the effect's middle.
rate = 80.0

[emitters.smoke]
position = [0.0, 0.7, 0.0]
texture = "assets:/textures/smoke.png"

[light]                        # Optional: a point light that glows with it.
color = [1.0, 0.5, 0.15]
intensity = 2.0
range = 3.5
```

A scene places it with one component:

```toml
[entities.campfire.transform]
position = [2.3, 0.05, 5.0]

[entities.campfire.particle_effect]
file = "assets:/effects/campfire.effect"
emitting = true                # Optional, for every emitter.
time_scale = 1.0
```

- The effect's emitters, and its light, become children of the entity, named after them
  (`flames`, `smoke`, `light`), so they move and turn with it, and `World::find` finds them to
  change one in code. Emitters are made in order of their names.
- Each emitter takes every setting in "The settings" above; a wrong one fails to load, naming the
  file and the emitter.
- **Hot reload:** save the file while the game runs, and every entity using it is made again with
  the new settings. Tune an effect this way, watching it in the game.
- The build checks the textures an effect names, as it does a scene's.
- In code, `runtime::build_particle_effect(world, entity)` makes an entity's children again, after
  changing its `ParticleEffect`.
- `samples/assets_3d/effects/campfire.effect` is the campfire both the particles sample and the
  render demo use.

## Making effects

Starting points, to tune by eye.

| Effect | Blend | Shape | Rate | Lifetime | Speed | Size → end_size | Colors | Other |
|---|---|---|---|---|---|---|---|---|
| Flames | additive | cone, radius 0.2, 15° | 60–100 | 0.5–0.9 | 0.6–1.1 | 0.4–0.6 → 0.2 | [1.6, 0.6, 0.16] → [0.9, 0.12, 0.02], alpha to 0 | gravity [0, 0.8, 0] |
| Sparks | additive | cone, 25° | 10–20 | 0.9–1.5 | 2–3 | 0.05 → 0.5 | [4, 2, 0.6] → [2, 0.4, 0.05], alpha to 0 | gravity [0, -3, 0], drag 0.6 |
| Smoke | alpha, textured | cone, 12° | 5–10 | 3.5–4.5 | 0.5–0.7 | 0.6–0.8 → 4 | grey, alpha 0.8 → 0 | spin ±25, drag 0.3, a little sideways gravity for wind |
| Dust puff | alpha, textured | sphere, radius 0.3 | burst 20, loop off | 0.8–1.2 | 0.5–1.5 | 0.3 → 2 | sand color, alpha 0.5 → 0 | drag 2, gravity [0, -0.5, 0] |
| Explosion | additive | sphere | burst 60, loop off | 0.3–0.6 | 4–8 | 0.3 → 0.1 | [6, 3, 1] → [1, 0.2, 0], alpha to 0 | drag 3 |
| Magic sparkles | additive | sphere, radius 0.5 | 30 | 1–2 | 0.1–0.3 | 0.04 | [0.6, 1.5, 3] → [0.3, 0.2, 2], alpha to 0 | gravity [0, 0.3, 0] |
| Falling snow | alpha | box, extents [10, 0, 10], high above the camera | 200 | 8–10 | 0 | 0.05 | white, alpha 1 → 1 | gravity [0, -1, 0], drag 1, max_particles 2000 |

**Tips:**

- **Glow comes from additive blending and colors above 1.** A flame color of [1.6, 0.6, 0.16]
  brightens what is behind it; stacked flames make a hot core. Fade alpha to 0 rather than the
  color to black for a soft end.
- **Fade everything out.** An `end_alpha` of 0 hides the moment particles die. Without it,
  particles pop out.
- **Fade in too.** An `alpha_over_life` starting at 0 hides the moment particles are born, such
  as smoke appearing out of nothing above a fire.
- **Shape with curves.** A flame that is widest a third of the way up, an explosion that swells at
  once and then shrinks, sparks that shoot out and then drift: each is one curve. The particles
  sample's effects use them.
- **Add a light.** A `point_light` beside a fire lights the ground around it, which particles
  can't, being unlit.
- **Layers make effects.** A campfire is three emitters on child entities of one: flames, sparks
  and smoke. Move or remove the parent and they all follow. Keep such effects in an effect file,
  as the samples' campfire is.
- **Smoke textures:** a white, lumpy, soft-edged puff on a transparent background, 64 to 128
  pixels across. The particle's color tints it. `tools/make_particle_textures.py` makes the demo's.
- **Random rotation and spin** stop a textured effect from looking like copies of one image.

### One-off effects

A hit, an explosion or a puff of dust happens once. Make an emitter with a burst, a duration of 0
and `loop = false`, on a new entity where it happens, and remove the entity once
`Particles::finished` says it has ended:

```cpp
const runtime::Entity boom = world.create_entity();
world.registry().get<runtime::Transform>(boom).position = hit_point;
world.registry().emplace<runtime::ParticleEmitter>(boom, explosion);   // A ParticleEmitter kept
m_effects.push_back(boom);                                             // for reuse.

// Each frame, after Particles::update:
std::erase_if(m_effects, [&](runtime::Entity effect) {
    if (!m_particles.finished(*m_world, effect)) {
        return false;
    }
    m_world->destroy_entity(effect);
    return true;
});
```

`Particles::burst(world, entity, count)` adds particles to any emitter at once, such as a burst of
sparks from a torch when it is hit; `Particles::restart` starts an emitter over.

## On the GPU

The `gpu` module ([ADR 0066](../adr/0066-gpu-particles.md), [ADR 0067](../adr/0067-gpu-trails.md))
is listed first by default. It takes the same emitters, scene files and effect files as `cpu`,
trails included, and moves their particles with a compute shader instead. The CPU only
keeps count of how many each emitter gives off, so tens of thousands cost the CPU next to nothing,
and the GPU a little more (see "Performance"):

```toml
[modules.android]
rhi = ["vulkan", "opengles", "null"]
particles = ["gpu", "cpu", "null"]
```

List `cpu` after it, or list `cpu` first for a game that wants its smoke sorted. Where the device can't run it, `runtime::Particles` takes the next module
listed and logs a warning: on a device without compute shaders, and on Mali GPUs with OpenGL ES,
whose vertex shaders can't read the buffers `gpu` keeps trails in.

What changes from `cpu`:

| | `cpu` | `gpu` |
|---|---|---|
| Blended particles | Each batch's particles farthest first | In the order of their slots; batches are still sorted by the emitter's place |
| At `max_particles` | No new ones until some die | The newest take the oldest's places |
| Trails | Each particle's points kept on the CPU | Kept on the GPU, and drawn for every slot that may hold a living particle |
| Most in a frame | 32,768 | No limit but each emitter's `max_particles` |
| `Particles::particles` from code | Each particle | None: they are only on the GPU |
| The same `seed` | The same particles every run | The same particles every run, but not `cpu`'s |

- **The slots born within the emitter's longest lifetime are drawn** each frame, the dead among
  them with no size ([ADR 0079](../adr/0079-lighter-gpu-particles-on-mali.md)): a steady effect
  draws about `rate` × its longest lifetime of them, and one whose particles have all died draws
  nothing. A dead slot drawn costs a little of the GPU's time. With trails, each slot drawn also
  draws a ribbon of `6 × trail_points` vertices, empty where it is dead.
- **Blended effects look right when their particles are small or alike**, such as snow, drops or
  dust. Big overlapping smoke can show nearer puffs behind farther ones; give smoke to `cpu` in
  a game that needs it sorted, since one module serves the whole game.
- **For one-off effects, reuse an emitter** and call `Particles::burst` on it, rather than making
  a new entity each time: each new emitter makes three buffers on the GPU, four with trails. Move
  it to each place before its burst: several bursts in one frame each come from where they were
  asked for ([ADR 0070](../adr/0070-gpu-bursts-in-place.md)), each away from where the emitter
  ends the frame costing one more small dispatch.
- `Particles::warm_up` and long frames work as with `cpu`: the time is moved on in steps of at most
  0.05 s when the frame is drawn, with bursts given off at the moment they were asked for. So a
  long warm-up makes that first frame long: 8 seconds of seven emitters took a phone 0.1 to 0.25 s.

## Performance

- **Count particles, not emitters.** Each live particle costs CPU time to move each frame, and
  covers pixels on screen. The profiler shows "Particles" drawn and "Particles alive".
- **Large particles near the camera are the cost on phones**: every pixel they cover is drawn once
  per particle over it. A screen full of overlapping smoke can cost more than the whole scene.
  Keep near smoke to fewer, more transparent particles.
- **Keep `max_particles` near what the effect needs**, so a long frame can't produce a flood.
- Particles out of view are still moved on, and drawn: there is no culling of effects yet.
- **Tens of thousands: `gpu` when the CPU is the slow part.** With about 26,000 particles, `cpu`
  costs a phone 6 to 13 ms of CPU time a frame, mostly in sorting them, and `gpu` 1 to 2 ms. But
  `gpu` gives the GPU more to do: 0.5 ms more on a Snapdragon 778G, and on a Mali-G76, about 3 ms
  with 35,000 particles, where a game whose GPU is already the slow part gets longer frames with
  it, some longer still (ADR 0066, 0079). Profile both on your slowest phone.

## Checking

`samples/render_demo` has a campfire in the front right of the yard: additive flames and sparks,
textured smoke drifting with a little wind, and a point light. Its screenshot checks set
`demo.particle_time`, which warms the effects up for that many seconds and then holds them.

[samples/particles](../../samples/particles) has an effect from each row of "Making effects": the
campfire, a fountain, magic sparkles, falling snow, and an explosion that has no rate, only bursts,
which the game sets off with `Particles::burst`. A low mist on the ground shows soft particles.

[samples/gpu_particles](../../samples/gpu_particles) moves about 40,000 with the `gpu` module: a
great fountain, a cloud of sparkles, heavy snow, the campfire, and a burst of 3,000 sparks set off
from code.

| You see | Likely cause | Fix |
|---|---|---|
| Nothing | `particles` not listed, `Particles` not created or updated, the entity has no transform, or `update_transforms` isn't called first | Check the log for the module in use |
| A scene with an emitter doesn't load, naming the texture | `Particles` initialized before the `Renderer`, or a wrong path | Initialize the renderer first; check the path |
| Square particles | No texture, and you wanted one, or the texture has no alpha | Give it a PNG whose alpha is soft at the edges |
| Smoke glows | It is additive | Use `blend = "alpha"` |
| Fire looks dull and grey | It is alpha-blended, or its colors are at most 1 | Use `blend = "additive"` and colors above 1 |
| Particles pop out at the end | `end_alpha` is above 0 | Set `end_alpha = 0` |
| A hard line where particles meet the ground | Soft particles are off: on phones, without HDR, or `soft_particles = 0` | Turn them on, raise the emitter, or shrink the particles near the ground |
| Effects look the same next to each other | Same settings and seed | Give each a different `seed` |
| Some particles missing in busy scenes | More than 32,768 in a frame, with `cpu` | Lower rates, lifetimes or `max_particles`, or use `gpu` |
| The log says the particle module listed before can't be used | `gpu` on a device without compute shaders, or a Mali GPU with OpenGL ES | Nothing to do: the next module listed is used |

## Limits

Each of these is a later step on the roadmap:

- Sorting blended particles with the `gpu` module.
- `gpu` on Mali GPUs with OpenGL ES, once its trails don't read their points in the vertex shader;
  its particles already don't ([ADR 0080](../adr/0080-gpu-particles-as-instances.md)).
- Soft particles on phones by default, once they are cheap enough on Mali GPUs.
- Lit particles, and particles casting shadows.
- Blending between a flipbook's frames, for smoother slow animations.
- Collisions with the world.
- An editor for effects; effect files are edited as text, and hot reloading shows each change.

## How it works inside

1. **`runtime::Particles`** keeps one emitter of the `particles` module for each entity with a
   `ParticleEmitter`, and each `update` moves it on from the entity's world transform and copies
   its particles into the component.
2. **The `cpu` module** moves each particle by its speed, gravity and drag, removes the dead,
   gives off new ones at the emitter's rate, and works out each one's color and size from its age.
3. **`runtime::Renderer`** gives each emitter's particles, its texture and its blend to the
   renderer module as a `ParticleBatch`.
   With the `gpu` module, the component holds no particles: as the renderer gathers the frame, it
   asks the module to record its compute work for each emitter, and gets back a buffer of every
   slot's particle to draw (ADR 0066).
4. **The `forward` module** sorts blended batches and their particles farthest first, and draws
   each batch as instanced squares with `particles.slang`, facing the camera, after every surface
   of the scene. With soft particles, it draws them in a pass of their own after the scene's,
   reading the scene's depth to fade each one before what is behind it. A `gpu` module's batch is
   drawn with the same shader and pipeline, reading the module's buffer as the instances, in two
   draws where the run of slots drawn wraps past the last (ADR 0080), and its trails with
   `trails_gpu.slang`, one instance per slot, reading the points the compute shader keeps
   (ADR 0067).
