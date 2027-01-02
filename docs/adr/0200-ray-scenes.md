# 0200. Ray scenes

- Status: Accepted
- Date: 2027-01-01

## Context

Graphics cards since about 2018 can trace rays: a shader asks what lies between two places, and the card finds
it. Shadows, reflections and light between surfaces can all use that. First the card needs the scene in a
form of its own, made from the same triangles that are drawn.

Most cards that games run on can't do it, the minimum PC of
[Phase 18](../roadmap.md#phase-18-third-person-games-in-rich-places) among them, so nothing may depend on it.

## Decision

**An interface, `ray_scene`, keeps the world ready for rays.** Each frame the renderer gives it the solid parts, and it
says which of them rays can hit. The renderer finds another way for the rest.

- `hardware` has the graphics card do it. It builds each mesh once, keeps it while it is in use and for 120 frames
  after, and makes the list of where they all are in every frame. `[ray_scene] triangles_per_frame`, a
  million by default, limits how much is built in one frame.
- `null` has no scene, so nothing is traced.

**`rhi` gets what that needs:** `Device::supports_ray_scenes`, `create_ray_mesh` and `destroy_ray_mesh`, and
`CommandList::build_ray_scene`. Shaders find the scene at a binding of its own. Only `vulkan` has them, on cards with
`VK_KHR_ray_query`. The build compiles a shader file whose name ends in `_rays` for that alone.

**A project must ask twice:** list the module, and set `ray_tracing = true` under `[rhi]`. The second turns on
extensions of the driver, and makes every vertex buffer one that scenes can be built from. Without it, the
Vulkan device is made just as before.

**The renderer takes the scene** through `SceneRenderer::set_ray_scene`, which by default does nothing. Without rays, games
draw as they did.

## Alternatives

- **Ray tracing pipelines,** with shaders for what each ray hits. Ray queries do the same from any shader, without
  tables of shaders, and run on more cards.
- **Keeping the scene in the renderer.** A module can be swapped, left out or tested alone, as every feature here
  ([ADR 0006](0006-module-system.md)).
- **Direct3D 12 too.** Its shaders here are compiled for shader model 5, and rays need 6.5 and another compiler. It can come
  later behind the same functions, as can Metal. (Since [ADR 0205](0205-new-graphics-cards-with-direct3d.md),
  Direct3D 12 has it.)

## Consequences

- Characters aren't in the scene, as their joints move them in the vertex shader. Neither are plants, parts with
  holes cut out of a texture, and those that a game's shader moves. Characters come with reflections, which need them.
  (Characters and cut-out parts are since [ADR 0202](0202-reflections-and-light-by-rays.md).)
- A scene takes memory on the graphics card beside the meshes. How much depends on the driver.
- At most 65,536 parts are in a scene.
- No card of AMD's or Intel's has been tried yet.
