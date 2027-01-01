# 0198. Faces that change

- Status: Accepted
- Date: 2027-01-01

## Context

A face that never moves looks dead in a close shot, and [cinematics](0197-cinematics.md) are made of close shots. Artists
make expressions as shape keys: the same head, with its vertices moved into a smile. glTF calls them morph targets, and
the engine left them out.

## Decision

**An interface, `shape_keys`, gives a mesh a new shape.** It takes the vertices at rest and how much of each key shows, and
writes the vertices to draw. It runs on the processor, and keeps nothing between calls.

- `sparse` adds only the moves of the keys that show. A smile moves a few hundred vertices of a head's thousands.
- `null` leaves every mesh as it was made.

**The graphics card gets the finished vertices.** `rhi` has a new kind of buffer, `BufferUsage::DynamicVertex`, and
`CommandList::update_buffer`, which replaces what one holds between two render passes. No shader knows about shape keys, so
they work with every renderer, every backend and every material shader of a game, and a game without faces draws exactly
what it drew before. A skeleton still moves the vertices afterwards, so the head turns as always.

**Models bring their keys.** `parse_glb` reads the targets with their names and weights, and the clips that show them. Only
the parts that a key moves get vertices of their own, once for each entity whose face isn't at rest. These parts aren't
split into clusters.

**In the runtime, an entity has a `Face`.** Clips show keys by themselves, blended as the clips are. What the game shows,
by a key's name, goes in place of the clips' and eases in and out. `Face` can also blink, at moments that differ from one person to the
next. Faces out of view aren't worked out, and neither are those that haven't changed.

**Cinematics get `[faces]`**, through a new optional `Stage::face`. What it shows goes at the end.

## Alternatives

- **In the vertex shader**, with the moves in a texture or a storage buffer. Cheaper for a crowd of talking people. But each
  renderer, each pass and each material shader would need a second version, and OpenGL ES phones have little room for it.
  A module can't add that without the renderer, and a game like this shows a few faces at a time.
- **In a compute shader.** The same gain without the extra shaders, but not on every card and backend, and an upload is still
  needed for the weights. It can come behind the same interface's place in the runtime if faces ever take too long.
- **Bones in the face.** They work already, and suit a jaw or eyes. Expressions made by hand look better as shapes.

## Consequences

- All changes in one frame share 4 MB with the interface and debug lines, which is about 70,000 vertices. A face that
  doesn't fit keeps its shape and tries again in the next frame. A model with more than that in the parts that keys move
  stays at rest, and the log says so.
- A part with shape keys keeps its vertices in memory as well as on the card.
- Temporal anti-aliasing knows how the head moves, but not how the face bends. Expressions are too small and quick for it to show
  much; a large shape that changes quickly may blur for a moment.
- A light's kept shadow is drawn again in each frame that a face in it changes.
- Meshes that share a key's name share the key, so teeth and brows follow the head.
