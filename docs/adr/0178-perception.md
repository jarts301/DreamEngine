# 0178. Seeing and hearing

- Status: Accepted
- Date: 2026-12-29

## Context

In a game about hiding, what enemies notice is the game. It must feel fair: someone at the edge of an
enemy's sight has a moment to step back, noises give the player away, and an enemy that lost the
player remembers where they were.

## Decision

**A `perception` interface** takes watchers with their senses, those who can be noticed with a few
points on their bodies, and noises. For each watcher it keeps how sure it is of each one, from 0 to 1,
where they were last, and for how long it hasn't seen them.

- `senses` adds to that more quickly the nearer someone is, the more in front, and the more of their
  points are in sight. At 1 they are noticed. A noise adds to it as well, less from afar and less
  through walls, and so tells where to look without giving anyone away at once. What isn't noticed
  again fades until it is forgotten.
- `null` notices nobody.

**The module asks whether the way is clear, and the game answers.** `runtime::Perception` answers with
a ray in physics, against the layers the game chooses. The module knows no physics.

**The game says what is loud and what is dark.** It calls `make_noise` for a step or a fallen vase,
and sets `Noticeable::visible` for someone in the dark. The engine doesn't guess either from sounds or
lights.

## Alternatives

- **Seen or not seen.** One frame at the edge of an enemy's sight would give the player away.
- **Measuring the light on the player.** It ties the game's rules to the renderer and the player's
  graphics settings.

## Consequences

- Each watcher costs a few rays a frame, only for those within its sight.
- Smells, footprints and the like are for a game's own module.
- A watcher that tells others is the game's, with `tell`.
