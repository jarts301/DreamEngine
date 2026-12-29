# 0161. Animation graphs that choose a character's clips

- Status: Accepted
- Date: 2026-12-28

## Context

An `Animator` plays one clip and fades to the next ([ADR 0036](0036-skeletal-animation.md)). A
person who walks at any speed, in any direction, and swings a sword at the same time needs several
clips at once, and rules for when each plays. Written in a game's code, those rules are long, and
changing one means building the game again.

## Decision

**An interface, `animation_graph`, chooses the clips.** From a graph file, the numbers and flags a
game sets and the time that passed, it lists what plays now: which clip, at what time, how much of
it. It knows no skeleton and poses nothing, so it works with any `animation` module.

- `graph` reads a TOML file. A graph has layers; a layer is in one state at a time; a state is a
  clip, or several blended by one number, such as speed, or by two, such as the way it walks. A state
  changes to another when conditions hold, or after part of it has played.
- `null` plays nothing, which leaves models at rest.

**Clips blended in one state go through their cycle together**, at the length between theirs, so the
feet of a walk and a run land at the same time. Between points, each clip's part comes from gradient
bands (Johansen, 2009), which need no triangles and work with clips placed anywhere.

**A change may be interrupted.** The states that still show keep their shares of what the new one
leaves, so nothing jumps. A trigger, such as an attack, is remembered for a moment, so pressing a
button just before a state can take it still counts.

**A layer may move only some joints**, given by the topmost ones. `animation::Layer` got an optional
weight for each joint, and `AnimationSystem::supports_joint_weights` says whether a module looks at
them; `ozz` does. Each layer takes its joints from those before it, as far as it has faded in.

**In the runtime**, an `AnimatorGraph` beside the `Animator` takes over the choice of clips. Root
motion comes from the first layer. In each layer only the heaviest clip of the current state fires
events, so a blend of two walks makes one footstep. `AttachedToJoint` keeps an entity, such as a
sword, on a joint of its parent.

## Consequences

- Entities without an `AnimatorGraph`, and projects without the module, animate as before.
- Whoever makes the clips can change the graph while the game runs: it is loaded again when saved.
- A graph is made once for each model, and fails to load on a clip the model lacks or a misspelled
  name, saying which.
- An `animation` module without joint weights moves all joints with every layer, and the log says so.
- Layers replace what is under them. Layers that add to it, inverse kinematics and clips cut in two
  for one graph to join again are for later.
