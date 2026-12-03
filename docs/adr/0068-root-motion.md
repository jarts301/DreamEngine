# 0068. Root motion

- Status: Accepted
- Date: 2026-12-03

## Context

Skeletal animation (ADR 0036) poses a model in its own space. A walk made in Blender moves the
character over the ground as it goes, so its feet stay where they land; played as made, the
character walks away from its entity and jumps back each time the clip loops. Made in place
instead, the game has to move the entity at a speed matching the steps, and the feet slide whenever
the two differ, which they do during every change of clip. Root motion lets the clip move the
entity. It is the first of the character steps the roadmap puts first in Phase 12.

## Decision

**The runtime does it, without changing the animation interface.** `runtime::Animation` already
holds each clip's keys in the `ModelAsset`. For root motion it samples the root joint's keys itself,
linearly and rotations along the shortest arc as ozz plays them, at the clip's time before and
after each update, and works out how far the root moved and turned. The `animation` module still
only poses.

**What the root carries:** its moves over the ground, along the model's X and Z, and its turns
about the model's up axis, Y, measured as the heading of whichever of the joint's own axes lies
flattest at rest. Its height stays in the pose: a jump goes up in the pose, not the entity.

**Which joint is the root:** for each clip, the topmost joint it moves, worked out once per model.
A rig with a `root` bone under its hips gets that bone; one without gets its hips, whose sway then
moves the entity too. `Animator::root_joint` names another.

**Taking it out of the pose:** after the module poses the model, the root joint and every joint
under it are moved back over the root's place at rest and turned back to its heading at rest,
keeping their height. Fades blend first, so the pose taken back is the blended one.

**Moving the entity:** each clip's motion is measured as the character faced at the start of the
step, so a turning clip carries it along its curve. A step that runs past a looping clip's end is
measured in pieces, to the end and on from the start, as many times as it wraps; a clip that
doesn't loop stops at its end; negative speeds go back. While one clip fades into another, the two
clips' motion is blended by their weights. The result is turned by the entity's rotation and scaled
by its scale, then, with `RootMotion::Transform`, the default, added to its `Transform`, and its
rotation turned about its up axis. `RootMotion::Delta` keeps the pose over the entity but leaves the
`Transform` alone, reporting the motion in `Animator::root_moved` and `root_turned` for a game that
moves the character through a physics body or its own controller. `RootMotion::Off` plays clips as
made. Scene files set it with `root_motion = "transform" | "delta" | "off"`.

**Order:** games call `Animation::update` before `World::update_transforms`, so the entity is drawn
where root motion put it.

**A character to try it on.** `tools/make_sample_models.py` makes `walker.glb`: a blocky person of
15 joints, each part a box on one joint, with a `root` bone on the ground and clips "idle", "walk"
and "walk_turn" (45 degrees a cycle), keyed 30 times a second. Its legs are placed by a two-bone
solve so the foot bearing weight stays still on the ground while the root walks on.
`samples/characters` has two walk laps of an oval, half a lap apart, moved only by root motion as the
game fades between "walk" and "walk_turn", and a third idling between them.

## Checks

- Runtime tests: a stride along +Z moves the entity, past the loop's end too; the entity's turn and
  scale apply; a turning clip turns it, and the next clip goes on from where it faces; backward
  play; a height left in the pose; a fade blending two clips' motion; `delta` and `off`; clips that
  don't move their root; the scene file's keys.
- The characters sample measures, while each walker walks straight, how far the foot bearing its
  weight moves in the world each sixtieth of a second, and its null check passes only if that
  stays under 4 mm. It measured at most 0.09 mm. With the walkers held in place by `delta`, the
  same check measures 20 mm and fails.
- The sample's held picture matches on Vulkan, Direct3D 11 and 12, OpenGL, OpenGL ES and WARP on the
  PC; the animation sample's and render demo's pictures are unchanged. The Galaxy A52s and the
  Redmi Note 10S draw the same moment with Vulkan and OpenGL ES. The Galaxy A57 wasn't
  connected.

## Consequences

- Walks, runs and turns made with real travel play with planted feet, and changing clips moves on
  smoothly from where the character stands and faces.
- Existing clips that don't move their topmost joint, such as the tentacle's and most idles, move
  nothing, so `"transform"` as the default changes nothing for them.
- The root's height stays in the pose, so a root bone that moves up and down lifts the pose, not the
  entity; a game wanting jumps from clips moves the body itself, with `delta` for the rest.
- A character with a physics body needs `delta`: the body would otherwise overwrite the moved
  `Transform`. A character controller in `physics3d` is later work.
- The root is sampled twice per clip per update on the CPU, two keys each: next to nothing beside
  posing.
