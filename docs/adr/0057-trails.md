# 0057. Trails

- Status: Accepted
- Date: 2026-12-01

## Context

Particles are squares facing the camera (ADR 0038). Many effects are lines left behind something
moving instead: sparks that streak, fireworks, a sword's swipe, a comet's tail, a rocket's exhaust.
Drawn with particles alone, these need many small particles in a row, which cost more and still look
like beads on a string.

## Decision

### Drawing

The renderer interface gains `TrailPoint`, a position, width and color, and `TrailBatch`: trails one
after another, each a run of points from its tail to its head, with one texture and one way of
blending, as particles have. A `Frame` carries them in `trails`, and `FrameStats` counts trails and
their segments.

The forward renderers draw them with the particles, testing depth without writing it. They build
each ribbon on the CPU every frame: at each point, its two edges, across the way the trail goes and
the way to the camera, so it faces the camera however it turns, then two triangles a segment, sent
as the frame's vertices with `draw_vertices`, as debug lines are. `trails.slang` draws them
premultiplied, as `particles.slang` does: textured along and across, or brightest along the middle
and fading to the edges. The `sprites` renderer has no 3D scene, and draws none.

### Particle trails

`EmitterDesc` gains `trail_seconds`, `trail_points` and `trail_width`. The `cpu` module keeps, for
each particle, a ring of up to 32 points of where it was, one every `trail_seconds / trail_points`,
in one array beside the particles; particles that die are removed from both together, so a trail
stays with its particle. `ParticleSystem` gains `trail_points` and `trail_lengths`, giving them in
the order of `particles()`; the `null` module gives none. The runtime turns them into
`TrailPoint`s ending at the particle, narrowing to nothing and fading out toward the oldest.

### Entity trails

A `Trail` component, read from a scene's `trail`, follows its entity: Particles::update adds a point
where the entity has moved at least `min_distance`, ages them, and removes those older than
`seconds`. Its ribbon goes through them and the entity, changing from `width` and `color` at the
entity to `end_width` and `end_color` at the oldest. It needs no particles module, but lives with
Particles, which games already update every frame after moving things.

### The sample

The particles sample's explosion streaks with particle trails, and a comet the game moves around
the crystal leaves an entity trail. Its checks move the comet in the same fixed steps as the
particles, then hold everything. Its new picture matches on the five PC graphics backends and WARP;
on a Galaxy A57 (Xclipse 550) with Vulkan, and on a Redmi Note 10S (Mali-G76) with Vulkan and OpenGL
ES, whose two pictures are identical.

## Consequences

- Streaks and ribbons are one setting or one component.
- Ribbons are built on the CPU each frame: a few hundred trails of a few points each cost little, but
  thousands want the GPU, as particles do.
- A trail's points are where its entity was when Particles::update ran, so a trail is as smooth as
  the game's frame rate and `min_distance` make it. Smoothing between points, trails that stay in the
  emitter's space, and trails on the GPU aren't done.
- Trails are sorted only by their batch, so two blended trails crossing can draw in the wrong order;
  additive ones never show it.
