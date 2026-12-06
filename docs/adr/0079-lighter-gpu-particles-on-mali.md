# 0079. Lighter GPU particles on Mali GPUs

- Status: Accepted
- Date: 2026-12-06

## Context

The `gpu` particle module (ADR 0066) takes the CPU's work off phones but gave a Mali-G76 more to
do than `cpu` did with the same particles: 2.7 ms longer frames on the Redmi Note 10S, whose GPU is
its slow part. How that divided between the compute shader, the dead slots drawn and the vertex
shader reading a storage buffer wasn't measured.

It was measured here, on the Redmi with Vulkan, release builds of `samples/gpu_particles` with the
timeline profiler, 1,500 frames, builds alternating in one session. The sample's seven emitters
keep about 35,000 particles alive in 39,448 slots. Mean frame times, and for some the 95th
percentile:

| Build | Frame time |
|---|---|
| `gpu`, as it was | 23.5 ms, 95% under 26.5 |
| No dispatch, so every slot stays empty | 16.65 ms |
| Neither particles nor trails drawn | 16.8 ms |
| `cpu`, 32,768 drawn, its limit | 19.4 ms |
| `cpu`, all 35,000 drawn; and unsorted | 19.5; 18.8 ms |
| Every particle drawn a thousandth of its size: `gpu`; `cpu` | 18.05; 16.7 ms |
| `gpu` reading only position and size from the buffer | 23.2 ms |
| `gpu` drawing its slots in a scrambled order | 23.7 ms |
| `gpu` without the fragment shaders in the wait before each dispatch | 22.95 ms |
| `gpu` without drawing trails | 22.4 ms |
| `gpu` reading instances as vertex attributes, as `cpu` does | 22.75 ms, 95% under 23.8 |
| The same, and without the fragment shaders in the wait | 22.2 ms, 95% under 23.1 |

- The compute shader costs little: about 0.15 ms of frame time, with nothing drawn. Arm's Mali
  Offline Compiler gives it 27 load/store cycles a thread, and both vertex shaders, the
  attribute-reading and the buffer-reading one, the same cycles.
- The cost is in drawing. Pictures from both modules, a moment into the live sample on a PC, look
  the same, and their fragment shaders compile to the same code, so it isn't more pixels.
  Particles shrunk to nothing cost little with either module, but on a Mali that also skips the
  vertex shader's outputs for triangles that cover no pixels, so it doesn't say the fragments were
  the cost.
- Sorting, or the order of the slots, isn't it; nor are most of the reads from the buffer.
- Three things together are most of it: the trails of all 3,000 of the burst's slots, drawn every
  frame though the burst lives about a second in three, about 1 ms; reading the instances from a
  storage buffer rather than as vertex attributes, 0.75 ms, and most of the slow frames; and the
  wait before each dispatch for every earlier fragment shader, 0.5 ms. That wait includes the last
  frame's drawing, which a Mali, drawing tile by tile, does while the next frame's dispatches and
  vertices run; the first dispatch's wait ends that overlap.

## Decision

- **Only slots that may hold living particles are drawn.** The module keeps the births of each
  emitter's longest lifetime, each record's count and when it ended, on the emitter's own clock.
  Slots are taken in turn, so those born since are the slots before the next newborn's: the module
  gives the renderer that run, `GpuParticles::first` and `count`, wrapping after `slots`, and the
  renderer draws only it, particles and trails, reading slot `(first + instance) % slots`. An
  emitter whose particles have all died draws nothing. A slot that died early in the run is still
  drawn, with no size.
- **Vulkan's dispatches wait for fragment shaders only when one reading storage buffers may be
  running.** A fragment shader's SPIR-V says whether it declares a storage buffer; a pipeline with
  one marks the frame it is bound in, and a dispatch waits for fragment shaders only within the
  frames still in flight after it. The compute sample's fragment shader reads what its dispatch
  writes, so it keeps the wait; particles, read only by vertex shaders, don't.

Reading the instances as vertex attributes needs a new way to bind a storage buffer as instance
data, on every backend. It is left for the next step, with `gpu` on Mali GPUs with OpenGL ES, which
needs it too.

## Measurements

The sample on the Redmi with Vulkan, main against this step, alternating, three rounds:

| | Main | This step |
|---|---|---|
| Mean frame time | 23.5, 23.6, 23.5 ms | 22.7, 22.7, 22.6 ms |
| 95th percentile | 26.4, 26.6, 26.6 ms | 25.8, 26.0, 25.9 ms |

About 0.9 ms comes off the mean. `cpu` with the same particles all drawn still has frames 3.2 ms
shorter there.

Every sample's check that draws particles or runs compute shaders, the GPU particles, particles,
compute and characters samples, passes on every PC graphics backend and WARP. The GPU particles
sample's held picture is the same, pixel for pixel, as main's on the A52s with Vulkan and OpenGL ES
and on the Redmi with Vulkan, and with OpenGL ES, where it falls back to `cpu` as before.

## Consequences

- An emitter's dead slots cost the GPU only while some of its particles may live, so a one-off
  burst's emitter, with or without trails, costs nothing between bursts.
- `GpuParticles`, `ParticleBatch` and `TrailBatch` gain the run drawn; a batch with no slot count
  is drawn from its first slot, as before.
- The renderer's gpu particle and trail shaders read two more constants, which every backend
  passes.
- Games' fragment shaders that read storage buffers make dispatches wait as before.
- Most of the slow frames remain: `gpu` frames on a Mali-G76 vary more than `cpu` ones until
  instances are read as vertex attributes.
