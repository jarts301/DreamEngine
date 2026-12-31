# 0192. Vegetation

- Status: Accepted
- Date: 2026-12-31

## Context

Nobody places a meadow by hand. A scene should say what grows where, and look the same each time.

## Decision

**An interface, `vegetation`,** takes an area, how close plants stand, and a ground to ask for its height, and
gives the plants and cells of them.

- `instanced` puts one plant in each square of a grid, moved, turned and scaled by numbers from its seed.
  They look scattered but never pile up. Bare patches come from smooth noise.
- `null` grows none.

**In the runtime, a `plants` component describes an area, and `Vegetation` grows it** when it is first seen. The
ground is the triangles of models that the scene names, so no terrain or physics is needed. Nothing is saved: the
same settings give the same plants.

**The renderer draws them as crowds** ([ADR 0191](0191-crowds.md)).

**Two areas with one seed stand in the same places,** so a trunk and its leaves can be two models.

The engine brings no plants: models are an artist's work ([ADR 0137](0137-human-made-art.md)).

## Alternatives

- **Blades of grass made by the renderer.** It would look good without any model, but always the same, and
  it would be the engine's art rather than the game's.
- **Files of plants painted in the editor.** Good for places that must look just so. A brush can come later,
  through the same component.

## Consequences

- The ground must stand still. After moving it, a game calls `Vegetation::grow_again`.
- Growing takes the frame in which it happens, so a level does it as it loads.
- Nothing bumps into plants. A game that wants that gives the trunks bodies of its own.
