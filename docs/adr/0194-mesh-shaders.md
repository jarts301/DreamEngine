# 0194. Mesh shaders for detailed models

- Status: Accepted
- Date: 2026-12-31

## Context

A statue or a cliff of a million triangles has most of them out of view, or on the side that faces away. The graphics
card still works out every vertex to find that out. Simpler versions ([ADR 0032](0032-instancing-and-lods.md)) help
from afar, not up close, where a third-person camera stands.

Cards since about 2019 have mesh shaders: small programs that take the place of the vertex shader, and
can leave out groups of triangles before any of their vertices are worked out. ([ADR 0169](0169-what-the-graphics-card-can-do.md) finds out
which cards have them.)

## Decision

**An interface, `mesh_clusterer`, splits a model's parts into clusters** of at most 64 vertices and 124 triangles that
are near each other and face alike. Each has a ball around it, and a cone of the ways it faces.

- `meshoptimizer` does it with the library of that name, which the engine has already.
- `null` makes none, and models are drawn whole.

The runtime asks for clusters as a model loads, beside the game. Only still parts of at least
`[clusters] min_triangles` get them.

**`rhi` gets task and mesh shaders:** two shader stages, `PipelineDesc::task_shader` and `mesh_shader`,
`CommandList::draw_mesh_tasks`, and `Device::supports_mesh_draws`. Only `vulkan` has them, on cards with
`VK_EXT_mesh_shader`. The build compiles a shader file whose name ends in `_clusters` for that alone.

**`forward_hd` draws those parts by their clusters,** in its first pass and its lit one. A task shader looks at 32
clusters at a time, and leaves out those outside the view and those that face away. Both ways run the same vertex
code, so a part's picture is the same either way.

**All else is drawn as before:** other cards, graphics APIs and renderers, shadows, plants, characters, glass, simpler
versions, and parts that a game's own shader draws. A project that doesn't list a `mesh_clusterer` has nothing more
made or compiled at its start.

## Alternatives

- **A compute shader that writes a list of triangles to draw.** It runs on older cards too, but needs memory for the
  list and a wait before the draw. It could be added for cards without mesh shaders.
- **Clusters that also change with distance,** as in Unreal's Nanite. No versions to make or to see switch, for
  far more work: the clusters' borders must fit in every mix, and very small triangles need a rasterizer of
  their own.
- **Leaving out what is behind other things,** by the last frame's depth. The first pass already keeps hidden
  pixels from being lit. It can come later in the same task shader.

## Consequences

- On an RTX 5080 at 960x540, for the whole frame, with three hills of the `nature` sample in view, split into more
  triangles for the test, and no plants or shadows:

  | Triangles a hill | Whole | In clusters |
  |---|---|---|
  | 1,280 | 0.25 ms | 0.25 ms |
  | 82,000 | 0.44 ms | 0.40 ms |
  | 328,000 | 1.86 ms | 1.18 ms |
  | 1,310,000 | 7.6 ms | 4.6 ms |

  So `min_triangles` is 4,000 by default, and models of a few thousand triangles gain nothing.
- Clusters take memory on the graphics card: about 7 bytes a triangle.
- Shadows still draw every triangle of a model, or of its simpler version.
- At most 2,048 parts a frame are drawn in clusters, over both passes. The rest are drawn whole.
- `metal` can have the same stages later, behind the same functions. `directx12` has them since
  [ADR 0205](0205-new-graphics-cards-with-direct3d.md).
