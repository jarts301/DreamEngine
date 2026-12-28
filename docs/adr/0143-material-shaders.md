# 0143. Games write shaders for their materials

- Status: Accepted
- Date: 2026-12-22

## Context

Every model part is drawn with the renderer module's own shaders
([ADR 0033](0033-pbr-materials-and-normal-maps.md)). A game that wants leaves moving in the wind,
water, a toon look or a box that dissolves must carry a copy of the whole renderer module, and keep
it up to date by hand.

Materials are made in Blender, and glTF doesn't carry Blender's shader nodes. It does carry each
material's name.

## Decision

A game writes a **material shader**: a small Slang file that changes the standard surface at up to
three points. The engine keeps doing the lighting, shadows, instancing, skinning and alpha modes.

### Writing one

```slang
// shaders/leaves.slang
struct Parameters {
    [Default(0.15)] float strength;             // meters
    [Default(1.5)] float speed;
    [Default(1.0, 0.9, 0.6)] float3 tip_color;
};
#include "dream/material.slang"

struct Material : IMaterial {
    static override void move_vertex(inout MaterialVertex v) {
        const float sway = sin(time() * parameters().speed + v.origin.x);
        v.position.x += sway * parameters().strength * v.color.r;
    }
    static override void surface(MaterialPixel p, inout Surface s) {
        s.base_color.rgb *= lerp(float3(1.0), parameters().tip_color, p.color.r);
    }
};
```

| Function | Runs | Changes |
|---|---|---|
| `move_vertex` | For each vertex, after skinning, in the model's space; in the shadow passes too | Position, normal, tangent, texture coordinates |
| `surface` | For each pixel, after the model's own textures and factors are read | Base color and alpha, metallic, roughness, normal, occlusion, emission |
| `finish` | For each pixel, after lighting | The lit color, for rim light or a toon look |

A function that is left out does nothing, so an empty `Material` is the standard surface. A shader
that needs no light sets `unlit` in `surface`. `time()` is the app's time in seconds, which a game
can pause or set.

**Vertex colors** are read from the model for these shaders, so wind can be painted in Blender.
They take the place of a static vertex's unused joints, so vertices don't grow. Skinned parts read
white.

### Building it

```cmake
dream_add_game(my_game ... MATERIAL_SHADERS shaders/leaves.slang shaders/water.slang)
```

A renderer module lists the shaders to compile a game's through, in `dream_add_module`'s
`MATERIAL_VERTEX_SHADERS` and `MATERIAL_FRAGMENT_SHADERS`, and the build compiles each game shader
through them, for each graphics API the game lists: nine stages for each API. `forward_plus` shares
`forward`'s. `null` and `sprites` have none.

The contract, `dream/material.slang`, is part of `interfaces/renderer`, so another renderer module
can take the same game shaders. The module defines what differs between renderers: reading the
material's five textures, the sun, and the camera's position. The game's file is compiled inside a
namespace of its own, so its functions can have the names of the renderer's.

The compiler reports each parameter's name, default and place in memory for each API, and the build
keeps that beside the compiled shader. Games set parameters by name, with no layout rules to learn.
A parameter is a `float` or a `float2` to `float4`.

### Choosing it for a Blender material

A file beside the model, as animation events have ([ADR 0069](0069-animation-events.md)), with a
table for each Blender material name:

```toml
# models/tree.materials.toml
[leaves]
shader = "leaves"
moves = 0.3         # how far move_vertex moves a vertex, at most, in the model's units
strength = 0.2      # the shader's own parameters
```

- `materials.toml` in the model's folder does the same for every model there. The model's own file
  wins, table by table.
- `[leaves]` also matches `leaves.001`, which Blender names copies.
- `alpha_mode` and `double_sided` take the place of the model's, as a shader that cuts holes needs a
  cut-out material, whatever the artist exported.
- `moves` makes the part's box larger, so it isn't culled while in sight, and has the shadow passes
  move it too. Without it, the part casts the standard shadow, which is cheaper, and spot and point
  lights keep it between frames ([ADR 0061](0061-keeping-light-shadows.md)). Cut-out materials always
  cast their shadow through their `surface`, so that holes show in it.

### Changing it while the game runs

```toml
[entities.tree_3.mesh.parameters]
strength = 0.4
```

From code, the same through `MeshRenderer::parameters`. Entities with their own parameters get
draws of their own. For many copies that each differ, such as the boxes of a level,
`MeshRenderer::entity_values` gives each two numbers that the shader reads, and they stay in one
instanced draw. [ADR 0156](0156-four-numbers-for-each-entity.md) added two more.

### When a shader is missing

| When | What happens |
|---|---|
| The material file names a shader the game doesn't build | The build fails, naming the file and the shader |
| The file names an unknown parameter, or a material the model hasn't | A warning when the model loads; the rest applies |
| The shader's files are missing or don't load at run time | One warning, and the part is drawn with the standard surface |
| A shader is broken while hot reloading | The error is logged, and the last working one stays |
| The renderer module takes no material shaders | One line in the log, and the standard surface |

### Inside

- `forward.slang` calls the three functions only when compiled for a material shader.
- Time and parameters go in the per-draw uniform block (binding 8), which every graphics backend
  has and nothing uses since [ADR 0071](0071-joints-once-per-frame.md). The two numbers for each
  entity use two unused components of the instance's data.
- The shader, and an entity's own parameters, join the key that groups parts into draws.
- Pipelines are made when a model that needs them loads, not in the middle of a frame. One that a
  frame needs all the same, such as after the game changes a material, is made then.
- OpenGL and Direct3D 12 took 16 KB of a frame's memory for each per-draw block, whatever its size.
  They now take what it holds, as Vulkan did. A frame has room for 8192 draws with their own
  parameters, and leaves out the rest with a warning.
- `SceneRenderer` gets optional functions with defaults, so existing renderer modules and games
  build unchanged. Nothing changes in how existing models look.

## Rejected

- **Whole shaders written by the game**, with its own lighting: each would have to follow every
  change to the engine's lighting, and get five passes right.
- **Naming the shader in Blender's custom properties**: it works only when the exporter's *Custom
  Properties* option is on, and changing a number would mean exporting again. It can be added later.
- **A shader graph**: a tool of its own, for later if ever.

## Not in the first version

- Textures beyond a material's five. A shader may read those five for anything. Two more slots
  would touch every graphics backend, and can come later without breaking games.
- Reading what is behind the surface, for refraction or foam at the water's edge. It needs the
  scene drawn in two passes, which costs phones a lot.

## What was checked

- The `material_shaders` sample, made from the other samples' models: swaying trees, dissolving
  crates, a rim-lit skinned walker and a rippling pool. Its picture matches on Vulkan, Direct3D 12,
  Direct3D 11, OpenGL and OpenGL ES on a PC, and on WARP in CTest.
- The other samples' pictures still match, and the renderer's own shaders are byte for byte what
  they were, in every format but Metal's, which wasn't compared.
- Reloading while the game runs: a changed shader and a changed material file are taken; a broken or
  missing shader file is refused, and the last one stays.
- A Galaxy A52s and a Redmi Note 10S, with Vulkan and OpenGL ES. The sample's frame with Vulkan, the
  mean of three rounds of 900 frames, taken in turns:

| | Galaxy A52s, GPU | Redmi Note 10S, whole frame |
|---|---|---|
| The standard surface | 9.6 ms | 17.0 ms |
| A material shader that does nothing, on every model but the trunks and the floor | 9.8 ms | 17.3 ms |
| The sample's four shaders | 10.6 ms | 19.7 ms |

Not checked: Metal. The shaders compile to Metal's language, but nothing was drawn, as that needs a
Mac.
