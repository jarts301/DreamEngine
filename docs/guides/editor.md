# The editor

`dream_editor` opens a project's scene, shows it, and saves it back as the same TOML file. This guide
is about filling a scene with it. The design is in ADRs [0046](../adr/0046-editor-v1.md),
[0175](../adr/0175-prefabs.md) and [0176](../adr/0176-editor-tools.md).

```powershell
C:/DreamEngineSDK/editor/dream_editor.exe space_crates                              # The project's scene.
C:/DreamEngineSDK/editor/dream_editor.exe space_crates/assets/scenes/cellar.toml    # Another of its scenes.
```

## Keys

| Do | How |
|---|---|
| Look around | Right drag turns, middle drag moves, the wheel goes nearer, F frames the selection |
| Select | Click a model, or the cross of a light or a camera, or a name in Entities |
| Select more, or take one out | Ctrl and click |
| Move, turn, scale | W, E, R, then drag a handle |
| Along its own axes, or the world's | X |
| Snap on or off | G. Hold Ctrl while dragging for the other way |
| Put down on what is below | End |
| Give up a drag | Escape |
| Copy, paste, duplicate | Ctrl+C, Ctrl+V, Ctrl+D |
| Remove | Delete |
| Save, undo, redo | Ctrl+S, Ctrl+Z, Ctrl+Y |

## Placing things

- **An arrow** moves along one axis, and **a square** along two.
- **The middle** puts the selected on whatever is under the pointer: a floor, a table, a wall. They
  stand on it by their box.
- **Rings** turn, and **bars** scale. The middle of the bars scales all three axes.
- **Snap** rounds to steps. The button beside it goes through the sizes. Moving along the world's axes
  goes to round places, so that things line up; along an entity's own, by round distances.

Your own first steps go in the editor's project file:

```toml
[editor_tool.handles]
move = 0.25    # Meters.
turn = 15.0    # Degrees.
scale = 0.1
```

With several selected, the handles are on the last one, and all of them move, turn around it and
scale together. Entities inside a selected one come along.

A copy lands where the original is, already selected: drag it away. Copied together, entities that name
each other, such as the two bodies of a joint, name each other's copies.

## Light for rooms

When the scene has a `baked_light`, whose box shows in the scene view, *Bake light* in the toolbar works out how
light spreads in its rooms and writes the files into the project. See [Light for rooms](baked-light.md).

## Prefabs

A prefab is a group of entities in a file of its own, used as often as you like. Change the file, and
every copy changes.

**To make one:** select the entities, type a name in the Prefabs panel, and press *Make a prefab*. They
move to `assets/prefabs/<name>.toml`, and a copy takes their place.

**To use one:** choose it in the panel and press *Add to the scene*. It appears in the middle of the
view.

**To change them all:** choose it and press *Open*, change it, save, and press *Back* in the toolbar.

**To change one copy:** click it once to select all of it, and again for the part under the pointer, or
choose the part in the tree. What you change there is for that copy alone. *Reset* beside a setting
takes the prefab's again.

In the scene's file, a copy looks like this:

```toml
[entities.lamp_1]
prefab = "assets:/prefabs/lamp.toml"

[entities.lamp_1.transform]
position = [4.0, 0.0, 2.0]

[entities.lamp_1.overrides.bulb.point_light]
intensity = 3.0
```

**In code**, a part is named after its copy: `world.find("lamp_1/bulb")`. Destroying `lamp_1` takes its
parts too. A component's reader that looks for another entity must use `context.find(name)`, which
finds those of the same prefab first.

Prefabs can hold prefabs. Bodies that physics moves are best alone or at the top of a prefab, as in any
scene.

## Your own tools and panels

A panel is an `editor_panel` module, and what the pointer does in the view an `editor_tool` module.
List yours in the project file of an editor of your own, beside or in place of the engine's:

```toml
[modules.windows]
editor_panel = ["hierarchy", "prefabs", "inspector"]   # All of them open.
editor_tool = ["handles", "null"]                      # The first that can be used.
```

## When something is wrong

| What you see | Why |
|---|---|
| "The scene can't be shown as it is" | The change is kept and the view shows the last scene that worked. Correct what the message names, or undo |
| No handles | Nothing is selected, or the editor's project file has no `editor_tool` |
| A prefab can't be made | The message says why. Most often something outside names an entity inside it, such as a joint |
| "overrides 'bulb', which prefab ... doesn't have" | The part was renamed or removed in the prefab. Correct the name in the scene's file, or remove that table |
| Comments vanished from a scene | Only those at its top are kept when the editor saves |
