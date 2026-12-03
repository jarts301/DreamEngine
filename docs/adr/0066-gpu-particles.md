# 0066. GPU particles

- Status: Accepted; its trails and default amended by ADR 0067
- Date: 2026-12-02

## Context

The `cpu` particle module (ADR 0038) moves every particle on the CPU, and the renderer sorts each
blended batch's particles and builds their instances on the CPU each frame. With about 22,000
blended particles, release builds measured 7.5 ms of CPU work a frame on a Galaxy A52s and 13.7 ms
on a Redmi Note 10S, most of it the renderer's sorting and instance building; the CPU path also
draws at most 32,768 particles a frame. Compute shaders and storage buffers are now in the graphics
interface (ADR 0064), so particles can be moved where they are drawn.

## Decision

A `gpu` particle module, `modules/particles/gpu`, behind the same `ParticleSystem` interface, taking
the same emitter settings, scene files and effect files as `cpu`.

- **The CPU only keeps count.** Each `update` adds to the time the emitter owes and to how many
  newborn it owes, by the same cycle of bursts, rate and duration as `cpu`'s. Bursts, from the
  cycle or `burst()`, are kept with the moment within that time they were asked for.
- **The GPU moves every slot.** Each emitter has three storage buffers: its particles' state (three
  float4 a slot), its instances for drawing (four float4 a slot, as `ParticleInstance`) and its
  settings and curves (30 float4). `particles_simulate_compute.slang` runs one thread a slot: the
  next newborn take the ring's next slots, from the same PCG random numbers as `cpu` seeded per
  particle, and the living move by gravity, drag and the speed curve; each slot then writes its
  instance, a dead one with no size. At `max_particles` the newest take the oldest's slots.
- **The work is recorded as the frame is drawn.** `ParticleSystem` gains `attach(device, read)`,
  `on_gpu()` and `record(emitter, commands)`, all with defaults that do nothing for CPU modules.
  `runtime::Renderer` calls `record` for each emitter as it gathers the frame, before any pass,
  and gives the renderer a `ParticleBatch` with the instance buffer, its slot count and the
  emitter's place. A long owed time, such as a warm-up's, is moved on in pieces of at most 0.05 s,
  up to 400, the newborn shared evenly between the pieces and each burst given off in the piece
  its moment falls in, from its own place (ADR 0070).
- **The renderer draws every slot from the buffer.** `particles_gpu.slang` is `particles.slang`
  reading each instance from storage slot 0 by its index instead of from instance attributes, and
  its pipelines have none, which `draw_indexed_instanced` now allows on every backend. Blended
  batches are still drawn farthest first, by the emitter's place; their particles are not sorted.
  The CPU path's limit of 32,768 a frame doesn't apply.
- **In SPIR-V, the instance's index is `SV_VulkanInstanceID`.** Slang turns `SV_InstanceID` into
  the instance index less the draw's first instance, which needs Vulkan's `shaderDrawParameters`
  and which OpenGL ES can't express. The engine's draws always start at instance 0, so the build
  defines `DREAM_SPIRV` for SPIR-V and the OpenGL cross-compile, and SPIRV-Cross is told the first
  instance is always 0.
- **Devices whose vertex shaders can't read storage buffers fall back.** OpenGL ES 3.1 lets a
  driver give vertex shaders none, and the Mali-G76's does. `Device::supports_vertex_storage()`
  says so, false there and true wherever `supports_compute()` is otherwise. The renderer makes the
  GPU pipelines only where it is true; the `gpu` module refuses to attach where it isn't; and
  `runtime::Particles` then takes the next module listed, so `["gpu", "cpu", "null"]` gives `cpu`
  on such a device, with a warning.
- **No trails.** An emitter with `trail_seconds` isn't made by `gpu`. Particles aren't readable
  from the CPU: `particles()` gives none.

## Measurements

Release builds of `samples/gpu_particles`, live, with Vulkan and the timeline profiler, 1,500
frames, each module run twice alternating in one session (the Redmi drifts between sessions); the
two runs of each agreed within 0.15 ms. Mean milliseconds a frame:

| Phone | Module | Particles drawn | CPU work | Frame time | GPU frame time |
|---|---|---|---|---|---|
| Galaxy A52s (Adreno 642L) | `cpu` | 32,190, at its limit | 6.9 | 9.6 | 9.6 |
| | `gpu` | 39,448 slots | 1.0 | 10.1 | 10.1 |
| Redmi Note 10S (Mali-G76) | `cpu` | 32,230, at its limit | 14.6 | 22.4 | |
| | `gpu` | 39,448 slots | 2.2 | 24.7 | |

`cpu` stops at its limit there, so the scene was run again with its snow cut to 8,000 slots, every
live particle drawn by both: about 26,000 live, in 31,448 slots for `gpu`.

| Phone | Module | Particles drawn | CPU work | Frame time | GPU frame time |
|---|---|---|---|---|---|
| Galaxy A52s | `cpu` | 25,930 | 6.0 | 9.3 | 9.3 |
| | `gpu` | 31,448 slots | 0.95 | 9.75 | 9.74 |
| Redmi Note 10S | `cpu` | 27,520 | 12.65 | 20.95 | |
| | `gpu` | 31,448 slots | 2.2 | 23.65 | |

With the same particles, `gpu` takes 5 ms of CPU time off each frame on the A52s and 10.5 ms on
the Redmi, and adds 0.45 ms of GPU time on the A52s and 2.7 ms to the Redmi's frames, whose
Mali-G76 is their slow part (ADR 0063, 0065). That extra work is the compute shader, the dead
slots drawn, and the vertex shader reading a storage buffer; how it divides between them wasn't
measured.

The first frame after the sample's 8-second warm-up moves 160 pieces for each of its seven
emitters, and takes 0.12 s on the A52s and 0.23 to 0.26 s on the Redmi.

## Checks

The sample's held picture matches on Vulkan, Direct3D 11 and 12, OpenGL, OpenGL ES and WARP on the
PC, and looks the same on the A52s with Vulkan and OpenGL ES and on the Redmi with Vulkan; on the
Redmi with OpenGL ES it falls back to `cpu`, as above, and draws the same scene. The Galaxy A57's
Xclipse 550 wasn't connected, so it hasn't run this module yet.

## Consequences

- Tens of thousands of particles cost the CPU next to nothing: 5 to 10.5 ms a frame less with
  26,000 on these phones. A game whose frames wait on the CPU gains that time, and its battery
  less CPU work. One whose frames wait on the GPU, as this sample's do on both phones, gains no
  frame time and pays for the GPU's work: about 0.5 ms on the Adreno, and 2.7 ms on the Mali,
  where `cpu` gives the shorter frames. The module is a choice per game, listed in `dream.toml`,
  not a replacement for `cpu`. Lowering its cost on Mali GPUs is a later step.
- Blended particles within an emitter are drawn unsorted. Small or alike particles, such as snow,
  drops and sparks, look right; big overlapping smoke can show nearer puffs behind farther ones.
  Sorting them on the GPU is a later step.
- No trails with `gpu`, and no reading particles from game code.
- Every slot of every emitter is drawn each frame, dead ones with no size, so `max_particles`
  matters more than with `cpu`.
- On Mali GPUs with OpenGL ES the game gets `cpu`. Reading the particles as instance data, from the
  module's buffer bound as an instance stream, would lift this, and is a later step.
- A long warm-up makes one long first frame; spreading a warm-up over frames, or a longer piece
  for it, is left until a game needs it.
- A new effect per hit makes three GPU buffers; with `gpu`, games reuse an emitter and call
  `burst`.
