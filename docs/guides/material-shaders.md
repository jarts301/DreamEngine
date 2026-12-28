# Material shaders: your own looks for Blender materials

This guide explains how a game gives its models leaves that sway, crates that dissolve, water, a toon
look or anything else the engine's standard surface doesn't do, without copying the engine's
renderer. [ADR 0143](../adr/0143-material-shaders.md) records why it works this way,
[ADR 0156](../adr/0156-four-numbers-for-each-entity.md) the numbers of each entity, and
[samples/material_shaders](../../samples/material_shaders) has every example here running.

## Summary

- A **material shader** is a small [Slang](https://shader-slang.org/slang/user-guide/) file that
  changes the engine's surface at up to three points. The engine still does the lighting, shadows,
  skinning, instancing and transparency.
- List it in `dream_add_game`, and name it in a file beside the model, by the **material's name in
  Blender**.
- It has **parameters** with names and defaults, which the file, a scene or the game's code sets.
- It works on every graphics API, and reloads while the game runs, like other shaders.

## A first shader

Leaves that sway. In the game's `shaders/sway.slang`:

```slang
struct Parameters {
    [Default(0.15)] float strength;             // How far the tips move in a normal wind.
    [Default(1.25, 1.2, 0.8)] float3 bent_color;
};
#include "dream/material.slang"

struct Material : IMaterial {
    static override void move_vertex(inout MaterialVertex v) {
        v.position += wind_on(v) * parameters().strength * v.color.r;
    }

    static override void surface(MaterialPixel p, inout Surface s) {
        s.base_color.rgb *= lerp(float3(1.0), parameters().bent_color, p.color.r);
    }
};
```

In the game's `CMakeLists.txt`:

```cmake
dream_add_game(my_game
    ...
    MATERIAL_SHADERS shaders/sway.slang)
```

And beside `assets/models/tree.glb`, in `assets/models/tree.materials.toml`:

```toml
[leaves]                # The material's name, as Blender shows it.
shader = "sway"         # shaders/sway.slang
moves = 0.35            # How far the shader moves a vertex, at most.
strength = 0.2          # The shader's own parameters.
```

And in the scene, [the wind](#wind) that moves them:

```toml
[entities.breeze.wind]
direction = [1.0, 0.0, 0.4]
```

`Parameters` always comes first, even when it is empty (`struct Parameters {};`), and then the
`#include`. A function that is left out does nothing, so an empty `Material` looks like the standard
surface.

## The three functions

| Function | Runs | Use it for |
|---|---|---|
| `move_vertex` | For each vertex, after the skeleton has moved it | Wind, waves, wobbling, growing |
| `surface` | For each pixel, before the light | Color, holes, wetness, patterns, glow |
| `finish` | For each pixel, after the light | Light around the edges, a toon look, tinting |

**`move_vertex(inout MaterialVertex v)`** works in the model's own space, before the entity's
position, rotation and scale.

| Field | Meaning |
|---|---|
| `position`, `normal`, `tangent` | In the model's space, to change. When a shape changes a lot, turn the normal too, or the light won't follow |
| `uv` | Texture coordinates, which the pixels read every texture with |
| `color` | The model's vertex color, white where it has none. What is written here reaches the pixels |
| `origin` | Where the entity is in the world, for making copies differ |
| `world_position` | Where the vertex is in the world, before it is moved |
| `to_model` | Turns a direction in the world into the model's space: `mul(v.to_model, direction)` |
| `entity_values`, `more_entity_values` | The entity's own four numbers, two in each |

**`surface(MaterialPixel p, inout Surface s)`** gets the surface as the model's textures and factors
say, and changes it.

| `Surface` | Meaning |
|---|---|
| `base_color` | Linear color. The alpha does what the alpha mode says: cut out, blend or nothing |
| `metallic`, `roughness`, `occlusion` | As in the [materials guide](materials.md) |
| `emissive` | Light given off, which blooms above 1 |
| `normal` | In the world. `from_tangent_space(p, direction)` turns a normal map's direction into it |
| `unlit` | `true` shows `base_color` plus `emissive` with no light at all, which is also the cheapest |

`MaterialPixel` has `uv`, `position`, `normal`, `tangent`, `bitangent`, `to_camera`, `color`,
`entity_values` and `more_entity_values`, with positions and directions in the world. Its `model_position` is where the pixel
is on the model as it was made, in the model's units. Use it for patterns that stay in place on the
model as it moves, such as cracks, noise or snow on its top.

**`finish(MaterialPixel p, Surface s, inout float3 color)`** changes the lit color, which is linear
and may be above 1.

All three can call:

| Function | Gives |
|---|---|
| `parameters()` | The shader's `Parameters` |
| `time()` | The game's time, in seconds |
| `wind()`, `wind_at(position)`, `wind_on(vertex)` | The scene's [wind](#wind) |

`surface` and `finish` can also call:

| Function | Gives |
|---|---|
| `base_color_map(uv)`, `normal_map(uv)`, `metallic_roughness_map(uv)`, `occlusion_map(uv)`, `emissive_map(uv)` | The material's textures, read anywhere, such as twice with moving coordinates for water. White, or a flat normal, where the material has none |
| `sun_direction()`, `sun_color()` | Toward the sun, and its light |
| `camera_position()` | In the world |

The shader's own functions and constants can have any names, also the engine's, other than those in
these tables.

## Parameters

A parameter is a `float`, `float2`, `float3` or `float4`. `[Default(...)]` gives its value when
nothing else does, and without it that is 0. Each place wins over the one before:

1. The shader's `[Default(...)]`.
2. The material file, for every entity with the model.
3. The entity, in a scene or from code:

```toml
[entities.tree_3.mesh.parameters]
strength = 0.4
bent_color = [1.0, 0.6, 0.3]
```

```cpp
registry.get<runtime::MeshRenderer>(tree).parameters.set("strength", 0.4f);
```

The log warns about a name the shader doesn't have, or a wrong count of numbers.

### Many entities that each differ

Entities that share a model and material are drawn together, in one draw. One with parameters of its
own gets a draw of its own, which is fine for a few and slow for hundreds. For many, use
**`entity_values`** and **`more_entity_values`**: two numbers each for every entity, which the shader
reads as it likes, at no cost.

```cpp
auto& mesh = registry.get<runtime::MeshRenderer>(box);
mesh.entity_values = {how_far_dissolved, seed};
mesh.more_entity_values = {frost, damage};
```

```slang
const float gone = p.entity_values.x;
const float frost = p.more_entity_values.x;
```

In a scene, they are `entity_values = [0.5, 1.0]` and `more_entity_values = [0.2, 0.0]` under
`[entities.<name>.mesh]`. What is left out is 0.

## The material file

| Key | Meaning |
|---|---|
| `shader` | The shader's file name, without `.slang`. Required |
| `moves` | How far `move_vertex` moves a vertex, at most, in the model's units. 0 if left out |
| `alpha_mode` | `"opaque"`, `"mask"` or `"blend"`, in place of the model's. A shader that cuts holes needs `"mask"`, and one that is seen through `"blend"` |
| `double_sided` | `true` or `false`, in place of the model's |
| Anything else | One of the shader's parameters |

- `tree.materials.toml` is for `tree.glb` alone. `materials.toml` is for every model in its folder.
  Where both name a material, the model's own file is used.
- `[leaves]` is also for `leaves.001`, `leaves.002` and so on, which Blender makes when it copies a
  material. A table of its own, `["leaves.001"]`, wins.
- Changing the file while a debug build runs reloads the model.

### `moves` matters

Set `moves` whenever the shader moves vertices, or cuts holes that change with `time()`. It does two
things: the model isn't culled while its moved part is still in view, and its shadow moves with it.
Without it the shadow stays still, which costs less.

A material with `alpha_mode = "mask"` always casts the shadow of its holes. When only `time()` changes
them, set a small `moves`, such as `0.001`: spot and point lights otherwise keep the shadow they drew
before.

## Wind

A scene has one **`wind`**, which every material shader can read, so leaves, grass, flags and water
all move together. It moves nothing by itself.

```toml
[entities.breeze.wind]
direction = [1.0, 0.0, 0.4]
strength = 1.0
gusts = 0.5
```

| Setting | Default | What it does |
|---|---|---|
| `direction` | `[1, 0, 0]` | Where it blows, along the ground. Its length and its height don't matter |
| `strength` | 1 | 1 is the wind that shaders are made for, 0 is none, and 2 a storm |
| `gusts` | 0.5 | How much gusts add and take away: 0 is steady, and 1 dies down between gusts |

| Function | Gives |
|---|---|
| `wind_on(v)` | In `move_vertex`: the wind at that vertex, gusts included, in the model's space, so a tree leans with the wind however it is turned |
| `wind_at(position)` | The wind at a place in the world, gusts included |
| `wind()` | The wind without its gusts, in the world, such as for the way that waves run |

Each is a `float3` as long as the wind is strong, and 0 in a scene without a wind.

- **`moves` must cover the strongest wind** with its gusts: how far the shader moves a vertex in a
  wind of 1, times `strength * (1 + gusts)`.
- **For a storm**, change `strength` and `gusts` as the game runs, a little each frame:

  ```cpp
  auto& wind = world.registry().get<runtime::Wind>(world.find("breeze"));
  wind.strength = 1.0f + storm;
  ```

- **Set `direction` once**, when the scene loads. Turning it while the game runs moves the gusts to
  other places, which shows as a jump far from the middle of the world. With `gusts = 0` it doesn't.
- Particles and physics don't read it. Give them their own.

## In Blender

- **Name the materials.** The name in the material slot is what the material file uses.
- **Paint vertex colors** to tell a shader where to act, such as black at a branch and white at the
  leaves' tips. In the glTF exporter, set *Data > Mesh > Vertex Color* to *Active*: the default,
  *Material*, exports them only when the material's nodes multiply the base color by them. The
  standard surface leaves vertex colors out, so painting them changes nothing else. Models with a
  skeleton read white.
- **Give moving surfaces enough vertices.** A flat plane with four corners can't wave.
- **Shader nodes aren't exported.** glTF carries the Principled BSDF's values and textures alone.

## Time

`time()` is how long the game has run, and stops while the app is paused in the background. To slow
the wind with everything else, or stop it in a pause menu, give the renderer the game's own:

```cpp
m_renderer.set_material_time(m_game_seconds);
```

## When something is wrong

| What you see | Why | What to do |
|---|---|---|
| The build fails with an error in your `.slang` file | The shader has a mistake | Fix the line it names |
| "names the material shader ..., which isn't among the MATERIAL_SHADERS" | The material file names a shader that isn't listed | Add it to `dream_add_game`, or fix the name |
| The material looks standard | The table's name isn't the material's, or the log has a warning about the file | Compare it with the name in Blender, letter by letter |
| "is for a material ..., which the model doesn't have" | The same, told by the log | The same |
| The model disappears near the screen's edge | It moves farther than `moves` says | Raise `moves` |
| The shadow doesn't move | `moves` is missing | Add it |
| Holes draw as solid color | The material is opaque | `alpha_mode = "mask"` |
| Nothing moves in the wind | The scene has no `wind`, or its `strength` is 0 | Add one |
| Nothing moves, and vertex colors decide how much | The model has black, or no useful, vertex colors | Export them, or don't multiply by `color` |
| "too many draws with their own material parameters" | Thousands of entities have their own | Use `entity_values` |

## Cost

- What a shader adds is what its own code costs. `surface` and `finish` run for every pixel the model
  covers, so keep noise and loops short on phones, and prefer `move_vertex` where it can do the work.
- On phones, the sample's four shaders together add about 1 ms to a frame on a Galaxy A52s and 3 ms on
  a Redmi Note 10S. Shaders that do nothing add 0.2 and 0.4 ms.
- `moves` draws the shadow with the shader's vertices, in each shadow pass, every frame.
- Each shader adds 13 compiled files for each graphics API to the game, about 310 KB for Vulkan and
  190 KB for DirectX before compression, and each way of using it a pipeline, made when the model
  loads.
- A material in `"blend"` mode sorts and casts no shadow, as always.

## Not yet

- Textures besides the material's five. A material whose look comes from the shader can use its five
  for anything.
- Reading what is behind the surface, for refraction or foam where water meets the shore.
- Vertex colors on models with a skeleton.
- Material shaders in the `sprites` renderer, which draws 2D alone.

## For renderer modules

A renderer module takes the same shaders by listing its own shaders in `dream_add_module` under
`MATERIAL_VERTEX_SHADERS` and `MATERIAL_FRAGMENT_SHADERS`. The build compiles each once for each of
the game's, with `dream_material_source.slang` in the include path and `DREAM_MATERIAL` defined.
[dream/material.slang](../../interfaces/renderer/shaders/dream/material.slang) lists the functions
the module defines. The module then overrides `draws_material_shaders`, `load_material_shader` and
`prepare_material_shader` in
[scene_renderer.h](../../interfaces/renderer/include/dream/renderer/scene_renderer.h). One that
doesn't draws the standard surface.
