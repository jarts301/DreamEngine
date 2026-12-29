# Characters and cameras

How to make a person who walks through a level in 3D, and a camera that follows. The
[third_person](../../samples/third_person) sample has all of it, made of plain shapes. The design is
in [ADR 0158](../adr/0158-characters-and-level-collision.md) for characters and levels,
[ADR 0159](../adr/0159-mouse-capture.md) for the mouse, and
[ADR 0160](../adr/0160-camera-rigs.md) for cameras.

List the modules in `dream.toml`:

```toml
[modules.windows]
physics3d = ["jolt"]
camera_rig = ["third_person"]
```

`jolt` is the one with characters. `impulse` has none, and reports it: `physics.features()` says what
the backend in use can do.

## The level

Simple parts take boxes, as before. For the rest, a body takes its shape from a model:

```toml
[entities.hall.mesh]
model = "assets:/models/hall.glb"

[entities.hall.rigid_body]
motion = "static"
shape = "mesh"
model = "assets:/models/hall_collision.glb"
layers = ["level"]
```

| `shape` | What it is | For |
|---|---|---|
| `mesh` | The model's triangles as they are | Floors, walls and stairs. Static or kinematic bodies only. |
| `convex` | The model's points with a skin pulled tight around them, so no hollows | Rocks, furniture and anything that moves |

- Make the model at its real size: the Transform's scale doesn't change a body's shape.
- A model made for collision, with few triangles, is quicker than the one that is drawn.

### Layers

Name groups of bodies, up to 32, and say which each body belongs to and collides with:

```toml
[physics3d]
layers = ["level", "props", "people", "debris"]

[entities.shard.rigid_body]
layers = ["debris"]
collides_with = ["level"]
```

Two bodies meet only if each collides with the other. Without `layers`, a body is in the first one,
and without `collides_with` it collides with all.

Queries choose layers too, and can leave out an entity:

```cpp
const auto level = physics.layers({"level"});              // A Result: the name may be wrong.
const auto hit = physics.cast_ray(eye, forward, 20.0f, {.layers = level.value(), .ignore = hero});
const auto near = physics.cast_shape(physics3d::SphereShape{0.5f}, chest, {}, forward, 1.5f,
                                     {.ignore = hero});     // A ball, half a meter thick.
```

## The character

Its position is where its feet are, and what it looks like hangs under it:

```toml
[entities.hero.transform]
position = [0.0, 0.0, 9.0]

[entities.hero.character]
radius = 0.3
height = 1.8
max_slope = 50.0      # Degrees. It slides down what is steeper.
step_height = 0.4     # Meters.
layers = ["people"]

[entities.hero_model]
parent = "hero"
```

| Setting | Default | What it does |
|---|---|---|
| `radius`, `height` | 0.3, 1.8 | Its size, in meters |
| `max_slope`, `step_height` | 50, 0.4 | What it can climb |
| `mass`, `push_force` | 70, 200 | How it weighs on what it stands on, and how hard it pushes |
| `acceleration`, `air_acceleration` | 40, 8 | How quickly it reaches its speed, on the ground and in the air |
| `gravity_scale` | 1 | How strongly it falls |

The game says where it wants to go:

```cpp
auto& hero = world.registry().get<runtime::Character3D>(m_hero);
hero.walk = direction * 2.2f;       // Meters per second, over the ground.
if (input.was_pressed("jump")) {
    hero.jump = 4.5f;               // Only if it stands on something at the next step.
}
```

After each step, `hero.velocity` is how it really moved, which suits its animations, and
`hero.ground` whether it stands, slides or is in the air. Turn the entity as you like: its physics
is round.

To crouch, make it shorter. It says no where there is no room to stand up again, so ask each step
until it does:

```cpp
if (physics.resize_character(m_hero, 0.3f, wants_to_crouch ? 1.1f : 1.8f)) { ... }
```

`Physics3D::teleport` moves it elsewhere at once. Contacts, rays and overlaps find it by its entity.

## The camera

`FollowCamera` moves the scene's own camera, which mustn't have a parent:

```cpp
// on_start, after physics.initialize and loading the scene:
m_camera.initialize(app);           // Check this Result.
m_camera.attach(m_world.get(), &m_physics);
m_camera.follow(m_hero);
m_camera.set_obstacle_layers(physics.layers({"level"}).value());
app.set_mouse_captured(true);

// on_update:
m_physics.update_transforms(app.fixed_step_alpha());
m_camera.update(app, seconds);
hero.walk = m_camera.walk(app) * 2.2f;
m_world->update_transforms();
```

It turns with the captured mouse and with the actions `look_left`, `look_right`, `look_up` and
`look_down`, and `walk` reads `move_left`, `move_right`, `move_forward` and `move_back`. Leave out
the ones the game doesn't have.

| Call | What it does |
|---|---|
| `rig()->set_view(View::Orbit)` | Turns around the character from further back. `View::OverShoulder` goes close behind it. |
| `set_aiming(true)` | Comes closer, over the shoulder |
| `lock_on(enemy, 1.2f)` | Keeps an entity in view, at a height above its position, until given `k_no_entity` or it is gone |
| `rig()->set_direction(yaw, pitch)` | Looks another way at once |
| `follow(hero)` | Also after moving the hero to another place, to go there at once |

Leave small and moving things out of `set_obstacle_layers`, or they push the camera about.

```toml
[camera]
mouse_sensitivity = 0.08   # Degrees for each of the mouse's counts.
stick_speed = 180.0        # Degrees a second.
invert_y = false

[camera_rig.third_person]
lowest_pitch = -70.0
highest_pitch = 60.0
radius = 0.2               # Room kept to walls: more than the camera's z_near.

[camera_rig.third_person.over_shoulder]
height = 1.55
side = 0.45
distance = 2.2
fov = 60.0
```

`aim` and `orbit` have tables like `over_shoulder`'s. `camera.look()` changes the three `[camera]`
settings while the game runs, for a settings menu.

A fixed camera needs none of this: leave out `FollowCamera`, or list `camera_rig = ["null"]`.

## What isn't there yet

- Climbing, swimming and moving through small gaps by themselves.
- Characters in [rollback](rollback.md).
- Capturing the mouse on phones, which have none.
