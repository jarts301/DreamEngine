# Bodies that fit the ground

This guide explains how to have feet stand on stairs and slopes, heads look at things, and bodies fall
limp. The [bodies](../../samples/bodies) sample has all of it. The design is in ADRs
[0183](../adr/0183-inverse-kinematics.md) and [0184](../adr/0184-ragdolls.md).

You need a character with an animated model ([Animation](animation.md)) and, for feet and falls, physics
([Characters and cameras](characters.md)).

## Setting it up

List the modules in `dream.toml`:

```toml
inverse_kinematics = ["analytic"]   # Feet and heads.
ragdoll = ["jointed"]               # Falls. Needs physics3d = ["jolt"] for joints with limits.
```

Then create both in `on_start`, before the scene loads, and in this order:

```cpp
m_physics.initialize(app);
m_animation.initialize(app);
m_kinematics.initialize(app, m_animation);
m_ragdolls.initialize(app, m_animation, m_physics);

m_kinematics.set_physics(&m_physics, m_physics.layers({"level"}).value());
```

Each returns a result to check. There is nothing to call each frame: `Animation::update` and
`Physics3D::step` do the work. Update the animation after `Physics3D::update_transforms`.

Declare `Physics3D` and `Animation` before the other two in your class, so that they are destroyed
last.

## Feet

Add `legs` to the entity that has the model and the animator:

```toml
[entities.hero_body.legs]
joints = ["thigh_l", "shin_l", "foot_l", "thigh_r", "shin_r", "foot_r"]
```

Each leg is three joints: where the thigh begins, the knee and the ankle. A creature with six legs has
18 names. The other settings:

| Setting | Default | What it does |
|---|---|---|
| `hips` | the first thigh's parent | The joint that goes down so that the lowest foot reaches the ground |
| `knees` | `[0, 0, 1]` | Which way knees bend, in the model's space. For a straight leg only |
| `up`, `down` | 0.4 | How far over and under itself a foot finds ground, in meters. Use your character's step height |
| `tilt` | 35 | The most that a foot turns to lie on a slope, in degrees |
| `speed` | 14 | How quickly feet follow the ground |
| `enabled` | true | Eases in and out as the game changes it |

The model must stand on its own `y = 0`, with its feet flat.

In the air, legs do what their clips say. The runtime knows it from the `Character3D` of the entity, or
of the one it hangs from. Without a character, set `Legs::stands` yourself. Turn `enabled` off while
someone climbs, swims or sits.

## Heads

```toml
[entities.hero_body.look_at]
joints = ["chest", "head"]
shares = [0.3, 0.7]
target = "lamp"
```

The joints go from the lowest up, and the shares, which should add up to 1, say how much of the turn each
one takes. `target` is an entity, and `point` a place from it. Without a target, `point` is in the world.
Games mostly change it as they play:

```cpp
auto& look = registry.get<runtime::LookAt>(body);
look.target = nearest_thing;        // Such as what Interactions found.
look.enabled = nearest_thing != runtime::k_no_entity;
```

It turns up to `most` degrees (70) from straight ahead, and gives up on what is farther around than
`gives_up` (110). `eyes` is where the eyes are from the last joint, and `facing` which way the model
looks at rest: `[0, 0, 1]` for models from Blender.

## Falling

Describe the body's bones, each named after its joint. A prefab is a good place, as a person needs about
fourteen:

```toml
[entities.body.ragdoll]
mass = 75.0

[entities.body.ragdoll.bones.thigh_l]
to = "shin_l"        # Where the bone ends.
radius = 0.075
swing = 55.0         # Degrees it bends any way from how it is at rest,
twist = 20.0         # and turns around its length.

[entities.body.ragdoll.bones.shin_l]
to = "foot_l"
radius = 0.055
hinge = [1.0, 0.0, 0.0]   # A knee bends around one axis,
most = 130.0              # only back.

[entities.body.ragdoll.bones.head]
end = [0.0, 0.22, 0.0]    # No joint at its end, so a place in the joint's own space.
radius = 0.1
```

With a hinge, `least` and `most` go by the right-hand rule around the axis, in the model's space. For a
model that faces +Z, a knee bends from 0 to 130 around X, and an elbow from -130 to 0.
`samples/bodies/assets/prefabs/person.toml` has a whole person to start from.

Joints without a bone, such as fingers, go along with the one over them.

**To make someone fall:**

```cpp
auto& ragdoll = registry.get<runtime::Ragdoll>(body);
ragdoll.limp = true;
ragdoll.push(hit.point, direction * 40.0f);   // In newton-seconds. Optional.
```

It falls from the pose it is in, as fast as it moved. While it is limp:

- its `Character3D` is off, so it doesn't walk or stop others. Don't move the entity yourself;
- its entity goes along under the hips, so a camera follows it;
- rays find its parts as the entity with the character.

**To get up,** wait for `ragdoll.resting`, then set `limp` to false and play a clip:

```cpp
if (ragdoll.resting && waited_long_enough) {
    animation.play(world, body, ragdoll.face_up ? "get_up_from_back" : "get_up_from_front", 0.0f, false);
    ragdoll.limp = false;
}
```

Over `rise_seconds` the pose goes from how it lay to the clip. `ragdoll.toward` says which way over the
ground the head points: turn the entity so that the clip begins that way. Without such a clip, the body
swings up to whatever plays, which looks odd but works while you wait for one.

Leave the dead limp: once they rest, they cost almost nothing.

### Layers

A body's parts overlap at the joints, so they must not collide with each other. By default they are in
the last of the 32 physics layers and collide with everything else. If you name `collides_with` on your
level's bodies, or all 32 layers, give limp bodies a layer of their own:

```cpp
m_ragdolls.set_layers(m_physics.layers({"limp"}).value(), m_physics.layers({"level"}).value());
```

Characters stand on limp bodies and step over them. If they shouldn't, leave that layer out of the
characters' `collides_with`.

## When it looks wrong

| What you see | Why |
|---|---|
| Feet don't move | `set_physics` wasn't called, or the ground isn't in its layers |
| Knees bend backward | `knees` points the wrong way for your model |
| Feet float or sink on flat ground | The model doesn't stand on `y = 0` |
| A limp body falls through the floor | The floor's `collides_with` leaves out the limp bodies' layer |
| A limp body jumps apart | Its layer collides with itself, or two bones overlap the level as it falls |
| A knee bends sideways or the wrong way | The hinge's axis or the signs of `least` and `most` |
| It shakes at rest | Bones much lighter than those they hold. Make thin ones thicker, or raise `stiffness` |

## What to ask an animator for

- A flat rest pose with the feet on the ground, and every joint named.
- Two clips to get up, from the back and from the front, that begin lying flat.

## Limits

- A foot is its ankle's place alone, so toes can go into the edge of the next step.
- Hands don't reach for things by themselves. `InverseKinematics::reach` in the module can, from a
  `PoseAdjuster` of your own.
- Someone hit doesn't flinch in one arm while they stand: a body is limp as a whole.
- Capes, hair and chains come with a later step of the [roadmap](../roadmap.md).
