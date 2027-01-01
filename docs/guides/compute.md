# Compute shaders: work on the GPU that isn't drawing

This guide explains how to run compute shaders through the graphics interface: writing them,
storage buffers, dispatching, and reading the results in a draw. The design is in
[ADR 0064](../adr/0064-compute-shaders.md), and [samples/compute](../../samples/compute) is a whole
working example.

## In short

- A compute shader runs many threads at once, each doing a small piece of work: moving a particle,
  sorting a light, filling a cell. It writes **storage buffers**, which later dispatches and draws
  read.
- Name the file `<something>_compute.slang`, list it in the game's `SHADERS`, and load
  `<something>_compute.comp` with `ShaderStage::Compute`.
- `device.create_compute_pipeline(shader)`, then each frame, outside render passes:
  `set_uniforms`, `bind_storage_buffer`, `dispatch`.
- The engine places the barriers: what a dispatch writes is ready for every later draw and
  dispatch.

## Writing one

```hlsl
struct Uniforms {
    float4 grid;   // The same block set_uniforms sets for draws.
};

[[vk::binding(0, 0)]]
ConstantBuffer<Uniforms> uniforms : register(b0);

// Storage slot 0, which this shader writes.
[[vk::binding(10, 0)]]
RWStructuredBuffer<float4> cells : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void compute_main(uint3 thread : SV_DispatchThreadID) {
    const uint count = uint(uniforms.grid.x * uniforms.grid.y);
    if (thread.x >= count) {
        return;   // The last group has threads past the end.
    }
    cells[thread.x] = float4(1.0, 0.5, 0.25, 1.0);
}
```

To count in one number of an element, as with `InterlockedAdd`, make the element a struct of four
numbers. Metal can't count in one number of a vector, such as a `uint4`, and only a build on a Mac
notices.

- The entry point is `compute_main`. `numthreads` is a group's size; 64 suits phones and PCs.
- Storage slots 0 to 3 are written at `[[vk::binding(10 + n, 0)]]` and `register(un)`, and read, by
  any shader, at the same binding and `register(t(8 + n))`:

```hlsl
[[vk::binding(10, 0)]]
StructuredBuffer<float4> cells : register(t8);
```

- Elements are 16 bytes, `float4` or `uint4`. Pack smaller values into them, and turn bits with
  `asuint` and `asfloat`.

## Running one

```cpp
// Once.
const std::vector<std::byte> zeros(cell_count * rhi::k_storage_element_size);
rhi::BufferHandle cells = device.create_buffer(rhi::BufferUsage::Storage, zeros).value();
rhi::PipelineHandle fill = device.create_compute_pipeline(fill_shader).value();

// Each frame, before the pass that reads it.
commands.set_uniforms(uniform_bytes);
commands.bind_storage_buffer(0, cells);
commands.dispatch(fill, {(cell_count + 63) / 64, 1, 1});

commands.begin_render_pass(rhi::ClearColor{});
commands.bind_pipeline(draw);
commands.set_uniforms(uniform_bytes);
commands.draw_vertices(...);   // Its shaders read `cells` at storage slot 0.
commands.end_render_pass();
```

- `dispatch` takes how many **groups** to run, not threads: round up, and have the shader skip
  threads past the end.
- Storage buffers stay bound for the whole frame, through every pass, until another is bound at
  their slot.
- A draw can also read a storage buffer as its **instances**: `bind_instance_buffer(cells, offset)`
  in place of `bind_instances`, with a pipeline whose `instance_attributes` match what the compute
  shader wrote, from `offset` bytes on, a multiple of 16
  ([ADR 0080](../adr/0080-gpu-particles-as-instances.md)). On a Mali GPU with Vulkan this is
  faster than reading the buffer in the vertex shader. Direct3D 11 copies the buffer, once after
  each dispatch, to draw it.
- Check `device.supports_compute()` first; every backend has it, and the null backend runs nothing
  but checks the calls, so tests without a GPU still run the whole path.

## Limits

- Compute shaders can't read textures or write images yet.
- Storage buffers are filled when made, then only by shaders: there is no updating them from the
  CPU or reading them back yet.
- OpenGL ES 3.1 promises storage buffers in compute shaders only. Some drivers' vertex shaders,
  such as Mali GPUs', can't read them, which `Device::supports_vertex_storage` says.

## Checking

[samples/compute](../../samples/compute) fills a grid of colored cells with a compute shader and
draws them. Its checks compare the picture on every graphics backend: a dispatch that didn't run,
wrote the wrong cells, or finished after the draw would show.
