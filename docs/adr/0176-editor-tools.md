# 0176. Handles, snapping and copying in the editor

- Status: Accepted
- Date: 2026-12-29

## Context

The editor ([ADR 0046](0046-editor-v1.md)) moved things by typing or dragging numbers, one entity at a
time. Furnishing a room that way takes hours. It also built the whole world again for every change,
which a drag would do sixty times a second.

## Decision

**An `editor_tool` interface is what the pointer does in the scene view.** `handles` has arrows, rings
and bars to move, turn and scale, and snaps to round numbers. The middle of the move handle puts
things on whatever is under the pointer, and Drop lowers them onto what is below. `null` leaves
clicking to select. A tool sees the scene through `ToolScene`: where the selected are, what a line
meets, and lines to draw. It knows nothing of files or worlds, so its tests need neither.

**Several entities can be selected.** The one selected last is the main one: the inspector shows it, and
the handles are on it. One inside another selected one moves with it, and isn't moved twice.

**Moving changes the world in place.** A change of a position, a rotation or a scale goes to the
document and straight into the world's `Transform`. Any other still builds the world again.

**A drag is one step to undo**, however long it takes. Before, changes half a second apart were two.

**Copies name each other.** When a joint and both of its bodies are copied, the new joint holds the new
bodies. The scene loader tells which names each component looked up, so a word that only happens to
be an entity's name stays as it is.

**Prefabs show as they are.** A copy's entities are in the tree under it, and changing one writes an
override. A `prefabs` panel lists the project's, adds and opens them, and makes one from what is
selected.

**Clicks meet triangles**, not boxes, so a chair inside a room can be clicked.

## Alternatives

- **ImGuizmo**, a library of such handles. It draws with Dear ImGui, which only the `imgui` module
  knows of, and has no way to put things on surfaces. The handles are some 500 lines.
- **Changing `editor_panel` to draw in the view.** Panels are windows, all of them open at once. Of
  tools, one has the pointer.

## Consequences

- `SceneModel` gained functions with defaults, so a project's own panels still build.
- An editor with a project file from before has no handles until it lists `editor_tool`, and its new
  keys do nothing until they are among its actions.
- A copy of a game's own component that names an entity still names the old one, as the editor can't
  run its reader.
- Making a prefab is refused while a component on one side names an entity on the other.
- The handles work in 3D. A 2D scene still waits for a camera of its own.
