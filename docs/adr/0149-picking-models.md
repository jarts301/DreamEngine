# 0149. Finding the model under a finger

- Status: Accepted
- Date: 2026-12-23

## Context

`camera_ray` turns a touch into a ray ([ADR 0020](0020-first-game.md)), and `Physics3D::cast_ray` finds
what it meets, among entities with a physics body. Cards, pieces on a board or a shop's goods often
have no physics. A game had to give them bodies that nothing else uses, or write its own test.

## Decision

`runtime::pick_model(world, ray, pickable)` gives the nearest `mesh` that a ray meets, the point and
the distance.

- **It tests the boxes around a model's parts**, in the model's own space, so they turn and scale with
  it. For cards and crates that is their shape. The vertices themselves are only on the GPU, and
  keeping a copy in memory for every model would cost phones more than most games gain.
- **A box that the ray starts inside is passed over**, so a room or a sky around the camera isn't
  what every touch finds.
- **`pickable` says which entities count**, so scenery needs no mark of its own.
- **It isn't a module**: like `camera_ray`, it is a question about a world, with nothing to choose.

## Consequences

- Touching a card takes no physics.
- A model with an open or slanted shape is also found in its box's empty corners. For the exact
  shape, give it a physics body and use `Physics3D::cast_ray`.
- An animated model counts as it is at rest, and one that a material shader moves, as it is unmoved.
- It looks at every model in the world: right for a touch, not for hundreds of rays each frame.

## What was checked

- Tests of the nearest of two, a flat model, turned and scaled ones, the filter, and misses.
- The `ui` sample on a Galaxy A52s and a Redmi Note 10S, by touches sent through `adb`: a crate spins
  while it is held, the other doesn't, and holding the ground spins neither.
