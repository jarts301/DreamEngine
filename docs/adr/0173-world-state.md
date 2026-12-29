# 0173. Places that remember

- Status: Accepted
- Date: 2026-12-29

## Context

An area that unloads forgets what happened in it: the key the player took is back on its table when
they return. The same has to go into saves ([ADR 0097](0097-saves.md)), which keep whatever text a
game gives them.

## Decision

**A `world_state` interface that keeps values by name,** and writes them all as text and back.
`saved` keeps them in memory in a small text format, with numbers exactly as they were; `null` keeps
nothing, so every area is always new.

**A `remembered` component says what comes back.** `runtime::WorldMemory`, given to a `Level`, notes
each such entity when its area unloads: gone, if it was destroyed or taken out of the area, and else
where it is. The next time the area loads, those that are gone are left out, with their children, and
the others are put in their place before the game or physics sees them.

**What a thing is like is the game's to keep.** `memory.set(world, chest, "open", true)` keeps a
value for an entity, and `AreaLoaded` is when the game shows the chest open. Values without an entity
are the whole game's.

**The scene loader takes `SceneEdits`:** which entities to leave out, and what to do with each once
it is whole. A component that names an entity left out, such as a joint to it, is left out as well,
as the scene couldn't load otherwise.

## Alternatives

- **Saving every component of every entity.** A save would be large, and would break each time a
  component changes. Most of a room never changes.
- **Keeping areas in memory, hidden.** It is what loading in areas is there to avoid, and doesn't
  help with saves.
- **Destroying what is gone after the area loads.** The key would be seen on its table for a few
  frames, and physics would push things off it.

## Consequences

- Entities are known by their names, so renaming one in a scene makes old saves forget it.
- A crate pushed into the next area still belongs to its first one, and goes when that unloads.
- Speeds aren't kept: what was falling when its area unloaded falls again from there.
- Entities of no area can keep values, but aren't put back on their own.
