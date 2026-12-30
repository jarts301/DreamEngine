# 0177. Finding ways

- Status: Accepted
- Date: 2026-12-29

## Context

An enemy that walks straight at the player gets stuck behind the first table. Finding a way through
a level means knowing where someone of a given size can stand, and a level's areas load and unload
while the game runs ([ADR 0171](0171-level-streaming.md)).

## Decision

**A `navigation` interface** takes the level as pieces of triangles, and kinds of walkers, each with a
radius, a height, the steps it can climb and the slopes it can walk. It gives back ways as corners to
walk between in straight lines.

- `recast` uses [Recast and Detour](https://github.com/recastnavigation/recastnavigation) (zlib
  license). The level is cut into squares. A thread works out again those that a change touches, so
  loading an area or closing a door doesn't hold a frame up. Until it is done, the ways stay as they
  were.
- `null` finds no way.

**The level is what physics has.** `runtime::Navigation` hands the module every static body that isn't
a sensor. Nobody draws or bakes a map of ways, and what a character collides with is what it walks
around. Bodies that move don't count. A door or a barricade has a `NavigationBlocker`, which closes
the way while it is enabled and at rest.

**A `Navigator` component walks.** It sets `Character3D::walk`, so physics still moves the character
and an enemy can't pass through anything. It looks for a new way when its goal moves, when the level
changes and when it notices that it is stuck, but never each frame. Walkers go around each other and
around the player.

## Alternatives

- **Making the ways while the game is built.** It starts faster, but needs a file for each area,
  which goes out of date as a scene is edited. It can be added behind the same interface.
- **A grid.** Simple, but large for a large place, and it needs layers for floors above each other.
- **Detour's own crowd.** It moves the walkers itself, while here physics does. Only its part that
  chooses directions is used.

## Consequences

- The ways are ready some moments after a level loads. `finish` waits for them.
- Nobody jumps over gaps or climbs ladders yet, and only characters that walk upright find ways.
- Each kind of walker costs as much memory and work as the first, so a game should have few.
- A level can be about 900 meters across at the usual settings.
- The threads finish in no set order. A game that must run the same twice, such as one with rollback
  ([ADR 0120](0120-rollback.md)), waits with `finish`.
