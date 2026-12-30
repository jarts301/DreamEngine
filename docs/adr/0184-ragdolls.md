# 0184. Bodies that fall limp

- Status: Accepted
- Date: 2026-12-29

## Context

Someone who is hit on the stairs should fall down the stairs. A clip of a fall is made for one place,
and goes through walls and floats over steps in others.

## Decision

**An interface, `ragdoll`**, makes a body in the physics world from a list of bones, starting from a
pose and how fast it moves, and tells where each joint is as it falls.

- `jointed` makes a capsule for each bone, held to the one over it by a joint that bends as far as it
  does in life.
- `null` makes no bodies. The pose stays with its clips, and counts as at rest at once.

**`physics3d` gets a `SwingTwistJoint`**, for shoulders, hips and necks, and, with no swing, for knees
and elbows. Its limits are measured from how the body is at rest and not from how it is as it falls, so
a bent knee knows how much farther it can bend. `jolt` has it, as `Features::swing_twist` tells. With
`impulse`, which is frozen, `jointed` uses joints without limits.

**A limp body's parts don't touch each other.** They overlap where they meet, and would push each other
apart. They are in the last of the 32 physics layers, unless the game chooses others.

**In the runtime, the game sets `Ragdoll::limp`.** The body falls at the next update, and gets up when
it is false again: over `rise_seconds`, its pose goes from how it lay to what its clips say. While it
lies, its `Character3D` is off, which has a new flag for that, and its entity moves along under it, so
cameras and enemies still know where it is. `Ragdoll` says whether the body rests, whether it lies on
its back, and which way its head points, for the game to choose a clip to get up with.

**Bones are written by hand in the scene**, best in a prefab. Guessing them from the mesh would be right
for people and wrong for monsters.

## Alternatives

- **An entity for each bone.** Scenes would fill with entities that only the ragdoll understands.
- **Jolt's own ragdolls.** Only `jolt` could have them, and they need its own skeletons.
- **Muscles that hold a pose as it falls.** They need tuning for each character. A module can add them
  later.

## Consequences

- Two limp bodies go through each other.
- A character that gets up under something low is still inside it: the game should look for room.
- A body that falls is a little different on each kind of computer, so games over a network should send
  where it ends.
