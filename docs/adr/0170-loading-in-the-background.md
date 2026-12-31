# 0170. Loading in the background

- Status: Accepted
- Date: 2026-12-29

## Context

A game with connected places has to load the next one while the player walks toward it. Until now,
every load held the game up: `AssetManager::load` reads a file, decodes it and uploads it before it
returns, and a scene loads everything it names. Uploads were worse than they looked, as `vulkan` and
`directx12` waited for the graphics card after each one, and `vulkan` also when something was
destroyed.

A graphics device belongs to the main thread, in every backend, and OpenGL can't be used from
another without a second context. So a load has two parts: one that any thread may do, and one that
only the main thread may.

## Decision

**A loader in two parts.** `AssetManager::register_background_loader` takes a function that runs on a
loading thread, which reads, parses and decodes, and gives back another for the main thread, which
creates buffers and textures. That one is called until it gives the asset, so a model with ten
textures uploads one at a time. `load` runs both parts at once, so games that load as before see no
change. Models, textures, environments, sounds and the shapes of collision models load this way;
types with `register_loader` still load at once.

**`load_in_background` gives a `PendingAsset`.** The App ends loads each frame, for as long as
`[loading] milliseconds` says, 2 by default, and at least one step. `[loading] threads` sets how many
threads prepare, 2 by default, or 1 where the PC has up to four cores. Letting go of a
`PendingAsset` calls the load off.

**Scenes load through their own readers.** `SceneLoader::load_in_background` can't know from the
file what a component needs, as only its reader does. So it runs the readers first against a world
of its own, with `AssetManager::set_collecting`: a load of what isn't in memory starts in the
background and fails, and the reader runs again once it is there. When none misses anything, the
entities are built in the game's world, a few each frame. Physics and other systems see only whole
entities, each after its parent and those its joints name. A scene that fails, or that the game lets
go of, takes away what it built.

**Uploads don't wait.** `vulkan` and `directx12` count what they submit, and free an upload's memory,
and what the game destroys, once the frames that used it are done. They wait only when 64 MB of
uploads are under way, as while a game starts. The other backends' drivers did this already.

**Physics works shapes out ahead.** `PhysicsWorld::prepare_shape` is optional. `jolt` builds a mesh's
tree on the loading thread, and `create_body` finds it.

**What must be safe on several threads** says so: reading through `VirtualFileSystem` and an
`asset_source`, `texture_decoder`, `mesh_simplifier`, `tangent_generator` and `prepare_shape`. Files
are read one at a time.

## Alternatives

- **A graphics device for many threads.** Vulkan and Direct3D 12 allow it, but every backend would
  need it, and a copy queue of its own. The main thread's part is now short enough.
- **Loading what the asset database says a scene needs** ([ADR 0047](0047-asset-database-and-bundles.md)).
  It names files, not asset types: one file can be a color texture and a table of numbers. It also
  knows nothing of what a reader makes up, such as a name from two settings.
- **Core's `JobSystem`.** Its jobs share the frame's threads, and a load of 100 ms would keep one from
  the frame.

## Consequences

- A component reader may run several times, so it must only fill in the entity it is given. All of
  the engine's do.
- Walking through a row of rooms with 60 models each, in a debug build on a fast PC: the worst frame
  went from more than 250 ms to 17 ms with Direct3D 12, and from 168 to between 17 and 21 ms with
  Vulkan.
- One large texture still uploads in one step, and an environment is one step too. Models'
  textures now come later and only as large as needed ([ADR 0195](0195-texture-streaming.md)), each still in
  one step.
- A shader compiled for a material that is new still holds the frame up. The pipeline cache
  ([ADR 0168](0168-pipeline-cache.md)) helps from the second run.
