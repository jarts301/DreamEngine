# 0064. Compute shaders and storage buffers

- Status: Accepted
- Date: 2026-12-02

## Context

Moving particles on the GPU (ADR 0038) and sorting lights into clusters on it (ADR 0037) both wait
on compute shaders, which the graphics interface didn't have: shaders only drew, and read only
textures and uniform blocks. Every backend the engine targets has compute: Vulkan, Direct3D 11 and
12 at shader model 5.0, OpenGL 4.3 and OpenGL ES 3.1, the versions the OpenGL backends already ask
for.

## Decision

### The interface

- `ShaderStage::Compute`, and `Device::create_compute_pipeline` from a compute shader. Compute
  pipelines share the one layout of every pipeline: the uniform block of `set_uniforms`, which a
  dispatch reads too, and the slots below.
- `BufferUsage::Storage`: buffers compute shaders write, and any shader reads. Their contents are
  16-byte elements, `float4` or `uint4`, so one element size serves Direct3D's structured buffers,
  OpenGL's std430 blocks and Vulkan alike, and their size is a multiple of 16.
- Four storage slots, `CommandList::bind_storage_buffer(slot, buffer)`, bound for the whole frame,
  unlike textures, which each pass resets: a dispatch fills a buffer and later passes read it.
- `CommandList::dispatch(pipeline, groups)`, outside render passes. A dispatch's writes are seen by
  every later dispatch and draw, and it waits for earlier ones that read or wrote its buffers: the
  backends place the barriers, so games never do.
- `Device::supports_compute`, false by default, true on every backend's device; the null device
  runs nothing but checks every call, so a game's whole path runs without a GPU.

### Where storage buffers are

| Slot | Vulkan | Direct3D, compute writing | Direct3D, reading | OpenGL |
|---|---|---|---|---|
| 0 to 3 | set 0, bindings 10 to 13 | u0 to u3 | t8 to t11 | storage buffer bindings 0 to 3 |

Shaders declare them with the Vulkan binding and the Direct3D register together, as they do
textures (ADR 0013). OpenGL ES promises only four storage buffer binding points, so the shader build
gives the OpenGL shaders bindings 0 to 3 in place of 10 to 13.

### The backends

- **Vulkan:** storage buffer descriptors at bindings 10 to 13, every binding visible to compute too,
  and a small placeholder buffer for unbound slots, so every descriptor is valid. A dispatch has a
  pipeline barrier before it, from every shader stage's reads and writes, and one after it, to them.
- **Direct3D 11:** structured buffers with a shader resource view and an unordered access view each.
  A dispatch takes the buffers' read views off the drawing stages, writes through the access views,
  then puts them back; Direct3D 11 orders the rest.
- **Direct3D 12:** the one root signature gains four root shader resource views and four root
  unordered access views, root descriptors needing no heap. Each storage buffer tracks its state:
  writable for a dispatch, and readable by any shader after, the transitions ordering them.
- **OpenGL and OpenGL ES:** shader storage buffers, `glDispatchCompute`, and `glMemoryBarrier`
  after each dispatch.

### The shader build

A shader file whose name ends in `_compute` is compiled for its compute stage alone, to
`<name>.comp` and each backend's suffix; others are compiled for their vertex and fragment stages,
as before. Feature samples can bring their own shaders with `SHADERS`.

### The sample

`samples/compute` fills a 32 x 18 grid of colors in a storage buffer with a compute shader, one
thread a cell, and draws it over the window, a fragment shader reading each cell's color. Its
picture is the same to the pixel on the five PC graphics backends and WARP. A Redmi Note 10S
(Mali-G76) and a Galaxy A52s (Adreno 642L) draw the same grid with Vulkan and with OpenGL ES, each
phone's two pictures identical, so storage buffers are read in fragment shaders on both phones' GPUs
with both APIs. The Galaxy A57 wasn't connected for this step.

## Consequences

- GPU particles and GPU light sorting can be built on it, each a later step.
- Compute shaders can't read textures or write images yet, and storage buffers can't be updated
  from the CPU after they are made, nor read back; each comes when a feature needs it.
- Every barrier is a full one, from every shader stage to every other, which is simple and safe;
  finer ones can come if a profile shows them worth it.
- Reading storage buffers in vertex and fragment shaders works on every device here, but OpenGL ES
  3.1 only promises it for compute shaders; a device with none would fail to link such a shader.
