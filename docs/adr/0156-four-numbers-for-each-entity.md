# 0156. Four numbers for each entity, and a pixel's place on its model

- Status: Accepted
- Date: 2026-12-28

## Context

Entities that share a model are drawn together, and a game's material shader told them apart by two
numbers, `entity_values` ([ADR 0143](0143-material-shaders.md)). Toppler Valley needs four for
each box: its damage, its state, a random seed, and how much of the valley covers it. It packs them
two to a number, and takes them apart in the shader with `floor` and `frac`.

Its shaders draw patterns that stay in place on the model, such as cracks. For that they carry each
vertex's position in its color, which then can't hold a painted one.

## Decision

- **`more_entity_values` holds two more numbers**, beside `entity_values` in `MeshRenderer`, scenes
  and shaders. They are 0 where they aren't given.
- **`MaterialPixel::model_position`** is where the pixel is on the model as it was made, before its
  skeleton and `move_vertex` move it.

The four ride in the `w` of four columns of the matrices each instance already has, so an instance
is still 160 bytes and needs no other vertex attribute, of which skinned models already use all 16
that OpenGL ES promises. The standard shaders no longer add up the model matrix's `w`, which they
knew to be 0 and 1.

## Rejected

- **Four numbers in `entity_values` itself**, which reads better, but a shader that keeps them as a
  `float2` no longer compiles, nor does C++ that says `core::Vec2`.
- **As many numbers as a game likes**, in a buffer or a texture: a read for each vertex, and work in
  every graphics module, for a need nobody has yet.

## Consequences

- Games, scenes and shaders that use `entity_values` work unchanged.
- A shader that doesn't read `model_position` doesn't pay for it in its pixels.
