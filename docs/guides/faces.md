# Faces, hair and cloth

This guide explains how to give people expressions, and how to have hair, coats and tails swing. The
[faces](../../samples/faces) sample has both, with plain shapes. The design is in ADRs
[0198](../adr/0198-shape-keys.md) and [0199](../adr/0199-swinging-joints.md).

You need a character with an animated model first ([Animation](animation.md)).

## Setting it up

List the modules in `dream.toml`, for what you use of them:

```toml
shape_keys = ["sparse", "null"]     # Faces.
spring_bones = ["damped", "null"]   # Hair and cloth.
```

Create both in `on_start`, before the scene loads:

```cpp
m_renderer.initialize(app);
m_animation.initialize(app);
m_faces.initialize(app, m_renderer);        // runtime::Faces
m_swinging.initialize(app, m_animation);    // runtime::SwingingJoints, after Ragdolls if you have them
```

Each returns a result to check. In `on_update`, only faces have something to call:

```cpp
m_cinematics.update(*m_world, seconds);     // If any.
m_animation.update(*m_world, seconds);      // Swings the joints too.
m_faces.update(*m_world, seconds);
m_world->update_transforms();
```

Declare `Renderer` and `Animation` before these two in your class, so that they are destroyed last.

## Faces

### Making one in Blender

1. Finish the head's mesh. Its vertices mustn't change in number afterwards.
2. In *Object Data → Shape Keys*, add a key. The first is *Basis*, the face at rest.
3. Add a key for each expression, give it a name, and move vertices in Edit Mode.
4. Apply modifiers before, as Blender leaves shape keys out if it applies them in the export.

Names are what the game uses, so choose them once and keep them for all your characters. A useful set:

| For | Keys |
|---|---|
| Blinking | `blink_l`, `blink_r`, or one `blink` |
| Talking | `open`, and if you like `wide` and `round` for more of the mouth's shapes |
| Feeling | `smile`, `angry`, `afraid`, `sad`, for brows and mouth |

Teeth, brows and lashes may be meshes of their own. Give their keys the same names, and they follow.

Export with *Data → Mesh → Apply Modifiers* off, and *Data → Shape Keys* on, with *Shape Key Normals*. For expressions in
clips, turn on *Animation → Shape Keys* too.

### In the scene

```toml
[entities.hero_body.face]
blink = ["blink_l", "blink_r"]
```

It goes on the entity that has the model. All of it is optional; an empty table shows what the clips do. Without the table,
the face stays at rest.

| Setting | Default | What it does |
|---|---|---|
| `blink` | none | The keys that close the eyes now and then |
| `blink_every` | 4 | About how many seconds are between two blinks |
| `seconds` | 0.15 | How long what the game shows takes to come and go |
| `[….face.shows]` | none | What shows at first, by name: `smile = 0.3` |

### In the game

```cpp
auto& face = registry.get<runtime::Face>(hero_body);
face.show("afraid", 0.8f);      // From 0 to 1. Goes in place of what the clips do with this key.
face.hide("afraid");            // The clips' again.
```

`Faces::key_names(model)` lists the keys of a model. A name that the model doesn't have is logged once.

A clip of a gesture in an upper layer of an [animation graph](animation.md) changes only the keys that it moves.

### In a cinematic

```toml
[faces.keeper_smiles]
entity = "keeper"
key = "smile"
at = 3.0
times = [0, 0.4, 2, 2.6]
values = [0, 0.8, 0.8, 0]
```

See [Cinematics](cinematics.md). At the end, the face shows what it did before.

## Hair, coats and tails

### Bones for them

Put a chain of two to five bones down each strand or strip, and parent the first to the head, the chest or the hips. Skin the
mesh to them. Don't animate them: they swing by themselves. A coat needs a chain for each strip, such as four to eight around the
hips.

Model them as they hang. Their weight is in that shape already.

### In the scene

```toml
[entities.hero_body.swinging.chains.hair]
joints = ["hair_l", "hair_r"]       # The first joint of each chain.
swings = 2.0
damping = 0.4

[entities.hero_body.swinging.chains.coat]
joints = ["coat_front_l", "coat_front_r", "coat_back_l", "coat_back_r"]
swings = 1.5
radius = 0.03

[entities.hero_body.swinging.balls.leg_l]
joint = "thigh_l"
to = [0.0, 0.4, 0.0]
radius = 0.09
```

A chain goes down from its first joint to the tip, or to where it forks. Tables have names of your own.

| Setting of a chain | Default | What it does |
|---|---|---|
| `swings` | 2 | How often it swings in a second. 1 is heavy cloth or long hair, and 4 a stiff strap |
| `damping` | 0.4 | How soon it is still. 0 swings on and on, and 1 doesn't swing past |
| `gravity` | 1 | How much it falls to the side when its wearer leans or lies down |
| `wind` | 1 | How much the scene's `wind` moves it. Use 0 indoors |
| `radius` | 0 | How thick it is, for the balls |
| `end` | as long as the bone before | Where the last bone ends, in its joint's space. Needed for a chain of one joint |

Balls keep the chains out. `from` and `to` make a line of them, in the joint's space, as for a leg. In models from Blender, a bone
goes along its own Y axis.

From the game, `Swinging::enabled = false` leaves the joints to their clips, such as for people far away. Set `changed` after
you change the chains.

## What to ask an artist for

- A head, or a whole character, as `.glb` with the keys above.
- The same character with chains of bones in the hair and the clothes, named from the top down, such as `hair_1`, `hair_2`.
- A list of both kinds of names.

## Limits

- The mouth doesn't follow the voice by itself. Show `open` from a clip, a cinematic or your own code.
- Chains don't touch each other, walls or other people.
- There is no cloth that folds, such as a flag or a wide cape.
- The parts of a model that its keys move may have about 70,000 vertices together, and so may all faces that change in one
  frame. Keep the body a mesh of its own, apart from the head.
- Parts with shape keys aren't drawn in clusters, so keep a statue of a million triangles apart from a face.

## When something is wrong

| What you see | Why | What to do |
|---|---|---|
| The face doesn't move | No `face` on the entity with the model, or `Faces::update` isn't called | Add both |
| The log says a key isn't there | The name differs, or Blender left the keys out | Export without *Apply Modifiers* |
| Shading looks wrong on a smile | The keys have no normals | Turn on *Shape Key Normals* |
| Hair hangs too low | `gravity` on hair that wasn't modeled hanging | Model it hanging, or lower `gravity` |
| Hair shakes as they walk | `damping` too low | Try 0.6 or more |
| A coat goes through the legs | No balls on the thighs, or too small | Add them, with a `radius` a little over the leg's |
