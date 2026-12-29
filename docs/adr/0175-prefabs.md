# 0175. Prefabs

- Status: Accepted
- Date: 2026-12-29

## Context

A rich place holds the same things many times: lamps, barrels, doors with their frames. Copied into
each scene, a hundred lamps are a hundred places to change when the lamp does.

## Decision

**A prefab is a scene file.** It has nothing special in it, so the editor opens it, the build finds
what it needs, and people read it, as with any scene. They go in `assets/prefabs`, where the editor
looks, but any path works.

**An entity names the prefab it is a copy of**, and may change settings inside it:

```toml
[entities.lamp_1]
prefab = "assets:/prefabs/lamp.toml"

[entities.lamp_1.transform]
position = [4.0, 0.0, 2.0]

[entities.lamp_1.overrides.bulb.point_light]
intensity = 3.0
```

The prefab's entities are inside `lamp_1`, named `lamp_1/bulb` and so on. A prefab may use others, and
a scene can change what is in those too: `overrides."arm/bulb"`.

**The scene loader puts them in place before it builds anything**, on the loading thread when a scene
loads in the background. To the readers of components, the game, `remembered` and `SceneEdits` they
are entities like any other. A scene without prefabs takes the path it always did.

**A name inside a prefab means its own entities first**, then those of what it is in, then the
scene's. `ComponentContext::find` does this, so joints work without knowing of prefabs.

**It isn't a module.** What a scene file means must be the same in every game and tool, as with
parents and transforms. The editor's panel for prefabs is one (ADR 0176).

## Alternatives

- **Copying the entities in when the editor adds one.** No engine change, but changing the lamp
  changes nothing that is already placed.
- **A list of prefabs a game spawns in code.** Useful too, and a game can load a prefab as a scene into
  its world today, but level design belongs in the scene.
- **Putting them in place at build time.** Hot reload and the editor would need a second way.

## Consequences

- A changed prefab counts as a change of every scene that uses it, so hot reload loads them again.
- An override of an entity the prefab no longer has is an error that names both, not a setting
  quietly lost.
- An override can change and add settings and components. It can't remove an entity or a component.
- A name kept as text and looked up later, with `World::find`, isn't found inside a prefab by its
  short name. Use `ComponentContext::find` in the reader.
- Files that use each other in a circle, or that make more than 131,072 entities, are refused.
