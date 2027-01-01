# Animation: skeletons, skins and clips

This guide explains how to make animated models for DreamEngine, how to play their animations
from scene files and code, and what to check when they look wrong. The design is in
[ADR 0036](../adr/0036-skeletal-animation.md).

## In short

- Animated models are glTF files with an **armature**: a skeleton of joints, a mesh **skinned** to
  it, and one or more **animations**, which the engine calls clips.
- List `animation = ["ozz", "null"]`, create a `runtime::Animation` in `on_start`, and call its
  `update` every frame, then `World::update_transforms`, before rendering.
- Give an entity an `animator` with a clip's name, or call `animation.play(...)` to change clips
  with a smooth fade.
- A clip that moves the character over the ground, such as a walk, carries the entity on with it:
  **root motion**. Its feet stay where they were put down.
- An **animation graph**, a small file, can choose and blend the clips instead: by speed, by
  direction, and with the arms doing one thing while the legs do another.
- Moments in a clip, such as footsteps, are **events**, written in a small file beside the model,
  `<model>.events.toml`. `Animation::events()` lists those each update passed.
- At most **4 joints per vertex** and **256 joints per skinned mesh**.

## Setting up

```toml
[modules.windows]
platform = ["sdl3"]
rhi = ["vulkan", "directx12", "directx", "opengl"]
renderer = ["forward", "null"]
animation = ["ozz", "null"]

[modules.android]
platform = ["sdl3"]
rhi = ["vulkan", "opengles"]
renderer = ["forward", "null"]
animation = ["ozz", "null"]
```

| `animation` | What it does |
|---|---|
| `ozz` | Plays animation with ozz-animation (MIT): compressed clips, sampled and blended four joints at a time. |
| `null` | Leaves every model in its rest pose. |

```cpp
class MyGame final : public runtime::Game {
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // Before loading scenes that have animators.
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        // ...load the world.
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        // Animation first: root motion moves entities, which update_transforms then places.
        m_animation.update(*m_world, time.delta_seconds);
        m_world->update_transforms();
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    std::unique_ptr<runtime::World> m_world;
};
```

A skinned model drawn without an `Animator`, or in a game without `Animation`, stands in its rest
pose, the pose it was bound in.

## Playing clips

From a scene file:

```toml
[entities.hero.mesh]
model = "assets:/models/hero.glb"

[entities.hero.animator]
clip = "idle"        # The animation's name in the glTF file.
speed = 1.0          # Optional. 0 holds the pose; negative plays backward.
loop = true          # Optional. Otherwise it stops on its last pose.
playing = true       # Optional.
time = 0.0           # Optional. Where in the clip to start, in seconds.
root_motion = "transform"   # Optional; see "Root motion".
root_joint = ""             # Optional; see "Root motion".
```

From code:

```cpp
// Fade from whatever plays to "run" over 0.2 seconds.
if (auto played = m_animation.play(*m_world, hero, "run", 0.2f); !played.has_value()) {
    DREAM_LOG_WARNING("{}", played.error().message);   // The model has no such clip.
}

// A one-off that stops on its last pose.
m_animation.play(*m_world, hero, "jump", 0.1f, /*loop=*/false);

// Read or change it directly.
runtime::Animator& animator = m_world->registry().get<runtime::Animator>(hero);
animator.speed = sprinting ? 1.5f : 1.0f;
if (!animator.playing) {        // A clip that doesn't loop has finished.
    m_animation.play(*m_world, hero, "idle");
}
```

`Animation::clip_names(model)` lists a model's clips, and `Animation::duration(model, "run")` says
how long one lasts.

**Fades:** `play` blends the last clip out while the new one comes in, both moving on. 0.1 to
0.3 seconds suits most changes: shorter for snappy actions such as attacks, longer for walking into
running. With 0 the change is instant.

**Keeping clips in step:** to change between walk and run without the feet jumping, make both
clips the same length in steps, and start the new one at the matching time by setting
`animator.time` after `play`.

## Root motion

A walk, run or turn made in Blender usually moves the character over the ground as it goes, so its
feet stay where they land. Played as made, the character would walk away from its entity and jump
back each time the clip loops. With root motion ([ADR 0068](../adr/0068-root-motion.md)) the
clip's motion over the ground moves the entity instead, and the pose stays over it:

```toml
[entities.hero.animator]
clip = "walk"
root_motion = "transform"   # The default.
```

| `root_motion` | What happens |
|---|---|
| `"transform"` | The entity's `Transform` moves and turns with the clip. Its feet stay planted. |
| `"delta"` | The pose stays over the entity, which doesn't move; `Animator::root_moved` and `root_turned` say how far it would have, for a game that moves it itself. |
| `"off"` | The clip plays as made, moving away from the entity. |

- **What moves the entity:** the root joint's moves along the ground (the model's X and Z) and its
  turns about its up axis (Y). Its height stays in the pose, so a jump goes up and down in the
  pose, not the entity.
- **Which joint is the root:** for each clip, the topmost joint it moves. Give your armature a
  `root` bone on the ground, under the hips, and animate the character's travel on it; then the
  hips keep their sway and bob. With no such bone the hips are the root, and their sway from side to
  side moves the entity a little too. Name another joint with `root_joint`.
- **In place clips** that don't move their root, such as most idles, don't move the entity.
- **Fades** blend the two clips' motion by their weights, and long frames, loops and negative
  speeds all move the entity as far as the clip went.
- **Turning clips** turn the entity: a walk that curves left turns its `Transform`, and the next
  clip goes on from where it faces.
- **Physics:** a character moved by a physics body would have the body overwrite the `Transform`.
  Use `"delta"` and move the body by `root_moved` and `root_turned` instead.

```cpp
// With root_motion = "delta": the game moves the character, here through its own controller.
const runtime::Animator& animator = registry.get<runtime::Animator>(hero);
controller.move(animator.root_moved);            // In the parent's space, already scaled.
controller.turn(animator.root_turned);           // Radians, positive to its left.
```

Call `Animation::update` before `World::update_transforms`, so the entity is drawn where root
motion put it. Updated the other way round, it is drawn one frame behind its pose.

## Animation events

Events ([ADR 0069](../adr/0069-animation-events.md)) mark moments in a clip: a foot landing, a
swing connecting, a hand letting go. Write them in a text file beside the model, named after it:
`models/walker.glb` has `models/walker.events.toml`. Each clip has a table, named as the clip is,
listing for each event the times, in seconds from the clip's start, it falls at:

```toml
[walk]
footstep_left = [0.0]
footstep_right = [0.5]

["Armature|attack"]           # Quote clip names with characters TOML doesn't allow bare.
swing = [0.35]
hit = [0.42, 0.9]
```

After each `Animation::update`, `events()` lists the events it passed, in order, until the next
update:

```cpp
m_animation.update(*m_world, seconds);
m_world->update_transforms();                    // First, to know where the character is now.
for (const runtime::AnimationEvent& event : m_animation.events()) {
    if (event.name == "footstep_left" || event.name == "footstep_right") {
        play_footstep(event.entity);             // Also: event.clip, event.time.
    }
}
```

- **Each moment fires once as the clip passes it:** a frame fires what lies from its start up to,
  but not including, where it stops, so a moment on a frame's boundary fires in the next one.
- **Loops** fire on both sides of the wrap, and **long frames** fire each moment once however many
  laps they skip. A clip that doesn't loop fires its last moment as it runs out.
- **Played backward** (negative speed), moments fire as the clip goes back over them, latest first.
- **Fades:** only the clip fading in fires; the one fading out is silent.
- **Paused** or at speed 0, nothing fires.
- **Hot reloading:** change the file while the game runs and the model reloads with the new events.
  Adding the file to a model that had none works too.
- **Mistakes**, such as a clip the model doesn't have or a time past a clip's end, leave the whole
  file out, with a warning in the log naming the file.
- **Clip names with a dot** in them can't have events: the file's table names can't hold one.

The characters sample kicks up dust and plays a step at each `footstep_left` and `footstep_right`
of `samples/assets/models/walker.events.toml`.

## Animation graphs

A graph chooses which clips play, so the game only says how fast its character walks and what
happens to it ([ADR 0161](../adr/0161-animation-graphs.md)). List the module, and give an entity with
an `animator` the graph's file:

```toml
[modules.windows]
animation = ["ozz"]
animation_graph = ["graph"]    # `null` plays nothing.
```

```toml
[entities.hero.animator]
root_motion = "delta"          # The game moves the hero, such as with a `character`.

[entities.hero.animator_graph]
graph = "assets:/graphs/hero.graph.toml"
```

```cpp
auto& graph = registry.get<runtime::AnimatorGraph>(hero);
graph.set("speed", core::length(character.velocity));
if (input.was_pressed("attack")) {
    graph.trigger("attack");
}
m_animation.update(*m_world, seconds);
if (graph.is_in("swing", 1)) { ... }   // Of layer 1, the second.
```

The file, whole:

```toml
[parameters]                   # What the game sets.
speed = 0.0                    # A number and its first value,
armed = false                  # a flag,
falling = false
attack = "trigger"             # or something that happens once.

[graph]
layers = ["body", "arms"]      # The first moves every joint.
remember = 0.2                 # Seconds a trigger waits for a state that takes it.

[body]
start = "move"

[body.states.move]
blend = "speed"                # Clips blended by a number: here half of each at 0.75.
clips = ["idle", "walk", "run"]
at = [0.0, 1.5, 4.0]

[body.states.fall]
clip = "fall"

[body.states.fall.to.move]     # From fall to move,
when = ["!falling"]            # when all of these hold.
fade = 0.15                    # Seconds.

[body.any.fall]                # From any state to fall.
when = ["falling"]

[arms]
start = "free"
joints = ["spine"]             # Moves these joints and all under them, over the body.

[arms.states.free]             # Without a clip, the layer under it shows.

[arms.states.free.to.swing]
when = ["attack", "armed"]
fade = 0.1

[arms.states.swing]
clip = "swing"
loop = false

[arms.states.swing.to.free]
after = 0.9                    # Once this part of the clip has played.
```

- **Conditions** are a flag or trigger, `"armed"`; a flag that is off, `"!armed"`; or a number
  compared with `<`, `<=`, `>` or `>=`, `"speed > 2.5"`. Of several changes that could happen, `any`
  goes first, then the highest `priority`, 0 unless given, then the first by name.
- **By direction:** `blend = ["right", "forward"]`, with two numbers for each clip in `at`:
  `at = [0.0, 0.0,  0.0, 1.5,  1.5, 0.0]`.
- **Clips blended together play in step.** Make each cycle, such as a walk and a run, begin on the
  same foot.
- **`rate`** plays a state faster or slower: a number, or the name of one the game sets.
- **Feet that slide** mean that `at` isn't the speed each clip was made for.
- **Events** come from the heaviest clip of the state each layer is in, and **root motion** from the
  first layer.
- A mistake in the file is logged, with where it is, and the model stays at rest. The file is loaded
  again when it is saved while the game runs, and starts over.

The [combat](../../samples/combat) sample has a graph with two layers.

## Making animated models

### In Blender

1. **Model** the mesh in its rest pose. A T-pose or A-pose is usual for characters.
2. **Apply the object's scale and rotation** (*Object → Apply → All Transforms*) on both the mesh
   and the armature before binding. Unapplied scale is the most common cause of a model that
   explodes or shrinks when it animates.
3. **Add an armature** and parent the mesh to it *With Automatic Weights*, then fix the weights in
   *Weight Paint* mode.
4. **Limit each vertex to 4 joints:** *Weights → Limit Total* (limit 4), then *Weights → Normalize
   All*. The exporter limits them too, but doing it yourself shows you what you get.
5. **Animate** in the *Action Editor*: one action per clip, named as the game will play it:
   `idle`, `walk`, `run`. The glTF exporter writes each action as an animation. For root motion,
   move the character over the ground on a `root` bone under the hips, as it would really walk,
   rather than walking in place.
6. Stay within **256 bones** that deform the mesh. Bones that only control others (IK targets,
   poles) can be left out of the export with *Deform Bones Only*.

Export with *File → Export → glTF 2.0*:

| Setting | Value | Why |
|---|---|---|
| Format | glTF Binary (.glb) | The engine reads `.glb`. |
| Data → Mesh → Apply Modifiers | On, but not the Armature modifier | The skin must stay a skin. |
| Data → Armature → Use Rest Position | On | Binds the mesh as it rests. |
| Data → Armature → Export Deformation Bones Only | On | Leaves out control bones. |
| Animation → Mode | Actions | Every action becomes a clip. |
| Animation → Sampling Animations | On, rate 1 | Bakes constraints and IK into keys the engine plays. |
| Animation → Shape Keys | On, if clips move the face | See [Faces](faces.md), which also needs *Apply Modifiers* off. |

The engine plays keys linearly, as most exporters write them. Step keys and cubic-spline curves
are supported too, turned into linear keys as the model loads.

### Props held by a character

A mesh that isn't skinned but is parented to a bone, such as a sword parented to the hand, follows
that bone. In Blender, parent the object to the bone (*Parent → Bone*) rather than skinning it.

For things that change hands or are separate models, make an entity a child of the character's in the
scene, and give it an `attached`:

```toml
[entities.sword]
parent = "hero"

[entities.sword.attached]
joint = "hand_r"
position = [0.0, 0.0, 0.0]     # From the joint, in its own space. Optional, as is rotation.
rotation = [90.0, 0.0, 0.0]
```

### Checking a model

`samples/render_demo` has a tentacle, skinned to five joints, with clips "sway" and "curl". Press
N, or north on a gamepad (Y on Xbox, Triangle on PlayStation), to fade between them. Put a model in
`samples/render_demo/assets/scenes/yard.toml` with an `animator` to see it beside the tentacle;
hot reload picks up a re-exported model while the game runs.

[samples/animation](../../samples/animation) plays the tentacle's clips seven ways: at half and
twice the speed, backward with a negative speed, once with `loop = false`, and fading between clips
with `Animation::play` every two seconds.

[samples/characters](../../samples/characters) has a walker made by
`tools/make_sample_models.py`, with a `root` bone and clips "idle", "walk" and "walk_turn". Two walk
laps of an oval carried by root motion alone, the game only changing their clips, and the sample
checks that a foot bearing weight stays put: its report ends `feet=planted`.

| You see | Likely cause | Fix |
|---|---|---|
| The model stands still in its rest pose | No `Animator`, a misspelled clip name, `Animation` not created or not updated, or `animation` not listed | Check the log for the module in use, and the names `Animation::clip_names` gives |
| It explodes, stretches or shrinks when it moves | Unapplied object scale or rotation before binding | Apply all transforms on mesh and armature, rebind, re-export |
| Parts of it stay behind while the rest moves | Vertices with no weights, or weights to bones not exported | Weight every vertex; export deformation bones only after checking none of them deform |
| It loads with "a skinned vertex names joint N" | A weight to a bone that isn't in the skin | Re-export with the armature's deform bones, or clean the weights |
| It loads with "a skin has N joints" | More than 256 deforming bones | Merge or remove bones; split the character into parts |
| It looks rigid at the elbows and knees | Too few weights blending across the joint | Smooth the weights around joints |
| Feet slide or pop when changing clips | Clips not in step, or a fade too long | Match lengths and start times; shorten the fade |
| A walking character slides, or snaps back each loop | The clip walks in place, or `root_motion = "off"` | Animate the travel on a root bone; leave `root_motion` as `"transform"` |
| It walks with its pose a step behind its entity | `update_transforms` called before `Animation::update` | Update animation first |
| It wobbles from side to side as it walks | The hips are the root, and their sway moves the entity | Add a `root` bone under the hips, or set `root_joint` |

## Clips built at build time

The build builds every model's clips with the animation module the game lists for the platform,
the way the game would as the model loads, and writes them to a `.clips` file beside the model in
the game's assets (ADR 0072). The game reads them in place of building its clips, which for a
character with dozens of joints and clips can take a phone tens of milliseconds a model. Nothing
needs doing: a game that lists `ozz` gets them.

```toml
[clips]
cook = true        # false: clips are built as models load
tolerance = 0.0    # metres: above 0, leaves out keys that change no joint by more than this
```

- **By default every key is kept**, and a cooked clip plays exactly as one built as the model
  loads. Exporters bake a key every frame, so a `tolerance` such as `0.001` makes clips much
  smaller, but ozz's key reduction moves joints a little even then: the characters sample's feet
  slide 0.37 mm a frame with it against 0.08 mm without. Try it on your characters' feet and hands
  before shipping it.
- A model edited since the build, as when it is reloaded while the game runs, has its clips built
  as it loads, as does a game whose module isn't the one the build cooked with; the log says why.
- The `.clips` file is shipped beside the model, so a game ships each clip's keys twice: the
  model keeps them for root motion.

## Performance

Each frame, every character's joints are written once, into a texture every pass reads, and
characters that share a mesh and a material are drawn together, in one draw per pass however
many there are (ADR 0071). For crowds:

- **Share meshes and materials.** A hundred copies of one character cost about what one does in
  draws; a hundred different ones cost a hundred.
- **Keep characters in one part** where you can: each part is a draw per pass for every character
  that differs.
- **Keep joint counts down.** 30 to 70 joints is typical for a character; fingers and faces add
  many. Each joint costs 48 bytes a frame to send.
- The frame has room for **8192 joints** of skinned parts in all, over every character in view or
  not; parts beyond that aren't drawn, and the log says so once. Raise it, up to 16384, with:

  ```toml
  [renderer]
  max_skinned_joints = 16384
  ```

- The characters sample takes `[demo] crowd = N` for N more walkers, to see how many a device draws.
- Every animator is posed every frame, however far away: there is no lower update rate for
  distant characters yet.

## Limits

Layers that add to those under them are a later step on the roadmap.

Feet that fit the ground, heads that look at things and bodies that fall limp are in
[Bodies that fit the ground](bodies.md). Expressions, hair and cloth are in
[Faces, hair and cloth](faces.md).

## How it works inside

1. **`runtime::parse_glb`** reads the skeleton (every joint and every node above one), each skin's
   joints and inverse bind matrices, and each animation, into `ModelData`.
2. **`runtime::create_model_asset`** keeps them in the `ModelAsset`, with each skin's matrices at
   rest and a box per joint for each skinned part.
3. **`runtime::Animation`** builds each model's skeleton and clips in the `animation` module once,
   reading the clips the build cooked, which the model loader read from the model's `.clips`
   file, when they are in the module's form, and each `update` poses every `Animator` and stores each skin's matrices in it. For root motion,
   it samples the root joint's keys itself, before and after the step, moves the entity by the
   difference, and takes that motion out of the pose. It lists the events of each clip's
   `ModelClip::events`, which the model loader read from the events file, that the step passed.
4. **`runtime::Renderer`** gives each skinned part its matrices, as `MeshDraw::joint_matrices`, and
   a box made from its joints' boxes as posed.
5. **The `forward` module** draws skinned parts with the `_skinned` shaders, which move each
   vertex by its four joints before its instance's transform. Each frame it writes every pose once
   into the lights' texture, below the lights, three texels a joint, and each instance carries
   where its pose starts in its model matrix's first column's w.
