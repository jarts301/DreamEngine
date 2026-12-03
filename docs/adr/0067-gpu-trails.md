# 0067. GPU trails, and `gpu` listed first by default

- Status: Accepted
- Date: 2026-12-02

## Context

The `gpu` particle module (ADR 0066) refused emitters with `trail_seconds`, so a game listing
`["gpu", "cpu", "null"]` lost every effect with trails, with an error, rather than getting them
from `cpu`. The samples and the editor listed `cpu` first. Trails on the CPU (ADR 0057) keep a ring
of points per particle and build each ribbon's vertices every frame, which the `gpu` module can't
do, since its particles are only on the GPU.

## Decision

**The compute shader keeps the trails.** An emitter with a trail gets a fourth storage buffer: the
emitter's transform (three float4, or none for world space) and, for each slot, a header (how many
points it holds, the ring's next place, the time since the last point), the particle's color, its
place and trail width, and `trail_points` points. As with `cpu`, a point is stored each
`trail_seconds / trail_points`, before the particle moves; a newborn starts with none, and a dead
slot's header is cleared. The settings buffer gains a 31st float4 with the trail's points, spacing
and width. `check` takes the same trail settings as `cpu`.

**The renderer draws one ribbon instance a slot.** `GpuParticles` gains the trail buffer and its
points, and `TrailBatch` takes them in place of points. `trails_gpu.slang` is `trails.slang` with
`DREAM_GPU_TRAILS`: one vertex buffer of `(point, edge)` pairs, 6 vertices a segment, drawn
`6 × trail_points` vertices for each of `max_particles` instances, and each vertex reads its point
from storage slot 0. The ribbon is built as on the CPU: points from the oldest to the particle,
each side facing the camera, width and alpha growing toward the particle. Points past what a slot
holds collapse onto the particle, and a dead slot's ribbon onto nothing outside the view. The
pipeline is made only where `supports_compute()` and `supports_vertex_storage()` are, as the
particles' is.

**`gpu` is listed first.** The samples' and the editor's `dream.toml`, the README and the guide list
`particles = ["gpu", "cpu", "null"]`. Where the device can't run it, `runtime::Particles` falls back
to `cpu` (ADR 0066). The particles sample's checks use `gpu`, with a new reference picture; the
render demo's checks keep `cpu`, so both modules stay checked on every backend.

## Measurements

Release builds of `samples/gpu_particles` with `gpu`, live, with Vulkan and the timeline profiler,
1,500 frames, with and without the burst's trail (3,000 slots, 6 points each), each run twice
alternating in one session; the two runs of each agreed within 0.2 ms. Mean milliseconds a frame:

| Phone | Burst | CPU work | Frame time | GPU frame time |
|---|---|---|---|---|
| Galaxy A52s (Adreno 642L) | With trails | 0.99 | 10.4 | 10.4 |
| | Without | 0.92 | 10.1 | 10.1 |
| Redmi Note 10S (Mali-G76) | With trails | 2.4 | 26.2 | |
| | Without | 2.26 | 25.2 | |

The 3,000 trails cost the A52s 0.3 ms of GPU time and the Redmi's frames 1 ms, and the CPU next
to nothing.

## Checks

The `particles` and `gpu_particles` samples' held pictures match their new references on Vulkan,
Direct3D 11 and 12, OpenGL, OpenGL ES and WARP on the PC; the particles sample's comet and its
explosion's streaks look as they did with `cpu`. On the Galaxy A52s with Vulkan and OpenGL ES and
on the Redmi Note 10S with Vulkan, both samples draw their trails with `gpu`; on the Redmi with
OpenGL ES both fall back to `cpu` with a warning and draw theirs on the CPU. On the phones, where
soft particles are off, the particles sample's low mist shows harder bands where it meets the
ground with `gpu` than with `cpu`, its big blended particles being drawn unsorted. The Galaxy
A57's Xclipse 550 wasn't connected.

## Consequences

- Every effect works with either module, so `gpu` can be listed first and a game falls back to
  `cpu` only where the device can't run it.
- Every slot's trail is drawn, as every slot's particle is: an emitter with trails costs
  `6 × trail_points × max_particles` vertices a frame, the dead slots' degenerate.
- A batch's trails are drawn in the order of their slots, as `cpu`'s are drawn in its particles'
  order (ADR 0057): only batches are sorted.
- Blended particles are still unsorted with `gpu`, so a game whose big smoke needs sorting lists
  `cpu` first; one module serves the whole game.
- A game whose GPU is its slow part, as on the Mali-G76 phones (ADR 0066), may get longer frames
  with `gpu` first; the guide says to profile both on the slowest phone.
