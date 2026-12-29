# 0171. Levels that load in areas

- Status: Accepted
- Date: 2026-12-29

## Context

A place too large to keep in memory has to come and go around the player without a loading screen,
behind doors and corridors that hide it. [ADR 0170](0170-loading-in-the-background.md) loads a scene
without holding up the game. What is left is to decide which scenes, and to keep track of them.

## Decision

**A `level_streaming` interface that only decides.** It gets the areas of a level, each a box with
doors to others, and where the player is, and answers for each area: load, keep as it is, or unload,
with a priority. It touches no files and no entities, so it can be tested alone, and another module
can decide in another way, such as by what a cutscene needs.

- `areas` loads the area the player is in and those `doors` away, 1 by default, the nearest first. It
  keeps an area left behind for `keep_seconds`, 10 by default, so turning back at a door loads
  nothing. `distance` adds areas near the player that no door leads to, such as those seen from afar.
- `null` loads every area and keeps them.

**`runtime::Level` does it.** It reads a level file, loads one area at a time into the game's world,
gives each entity an `InArea`, and publishes `AreaLoaded` and `AreaUnloading`. It unloads a few
entities each frame, within the same time that loading has.

**A door asks before it opens.** `Level::is_ready` says whether an area is there. If the disk is slow,
the door waits: the player never sees an empty room, nor falls through its floor. That is the game's
code, as doors differ.

**All areas share one world and its coordinates.** What belongs to none, such as the player and the
sun, comes from a scene of its own.

## Alternatives

- **A world for each area.** Physics, light and enemies would stop at each door.
- **Cells of a grid,** as open worlds have. The places here are rooms joined by doors, and a wall
  hides more than distance does. A module for a grid fits the same interface.
- **Doors as entities of the engine.** They differ too much. `interaction`
  ([ADR 0174](0174-interaction.md)) helps a player open them.

## Consequences

- Areas forget what happened in them when they unload, unless `world_state` keeps it
  ([ADR 0173](0173-world-state.md)); `AreaUnloading` comes while the entities are still there.
- Coordinates are 32-bit, so a level can be some kilometers across.
- What is loaded is drawn when it is in view, also behind a wall, unless `visibility` leaves it out
  ([ADR 0172](0172-visibility.md)).
