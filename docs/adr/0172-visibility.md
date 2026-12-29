# 0172. Leaving out what is behind walls

- Status: Accepted
- Date: 2026-12-29

## Context

A level's areas load before the player gets to them ([ADR 0171](0171-level-streaming.md)), so there
is always more in memory than the player sees. The renderer skips what is outside the camera's view,
but draws the room behind a closed door, all of it, and then covers it with the door. On a card with
4 GB from 2016, that is time the room in front needs.

## Decision

**A `visibility` interface that only decides.** It gets places, each a box, and the openings between
them, and answers for a camera which places it sees and how much of each.

- `portals` starts from the place the camera is in and looks through its openings into the next
  ones. Each opening narrows the view to the rectangle it takes up on the screen, so a room two
  doors away shows only where both doors line up. A closed door ends it. It runs on the CPU, once a
  frame.
- `null` sees every place.

**When unsure, it is seen.** That holds for a camera in no place, an opening of unknown size and
what is in no place at all. A mistake costs drawing something, not a hole in the picture.

**`runtime::Sight` tells the renderer,** and `Level` fills it in from `[openings]` in the level file.
`Renderer::set_sight` turns it on. Models, lights and decals that touch only places out of sight are
left out.

**A model out of sight still casts its shadow.** `MeshDraw::in_sight` says it isn't to be drawn for
the camera, as the sun may throw its shadow into the room in front. The picture is the same with and
without it.

## Alternatives

- **Asking the graphics card** what was hidden in the last frame. It needs no openings, and finds
  what hides behind any large thing. It is also a frame late, so things pop in as a door opens, and
  every backend would need it. It fits the same place in the renderer later, for open landscapes.
- **Working out what each point sees ahead of time,** as older engines did. It takes a build step for
  each change of a level, and doesn't know which doors are closed.
- **Using `InArea`** rather than boxes. A crate pushed into the next room would vanish.

## Consequences

- Somebody has to write the openings into the level file. Without them nothing is left out.
- An area's box must hold everything in it. A tower that sticks out of its box disappears with it.
- Shadows of what is out of sight are still drawn, as nobody knows whether they reach the room.
- Particles and trails are drawn as before.
