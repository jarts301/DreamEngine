# 0080. GPU particles read as instances

- Status: Accepted
- Date: 2026-12-07

## Context

The `gpu` particle module (ADR 0066) keeps each slot's instance in a storage buffer its compute
shader writes, and the renderer drew them with a second particle shader that read that buffer in
the vertex shader, by the instance's index. ADR 0079 found that reading cost a Mali-G76 with
Vulkan about 0.75 ms a frame, and most of the slow frames, while every slot was drawn, and left
reading the instances as vertex attributes, as the `cpu` module's are, for this step.

Mali GPUs with OpenGL ES can't read storage buffers in vertex shaders at all, so there `gpu`
falls back to `cpu`. Reading particles as instances is one of the two things `gpu` needs there;
the other is its trails, which read their points in the vertex shader too.

## Decision

- **`CommandList::bind_instance_buffer(buffer, offset)`** binds a storage buffer, from `offset`
  bytes on, a multiple of 16, as the per-instance data, in place of `bind_instances`. Every
  backend has it:
  - Vulkan makes storage buffers vertex buffers too, binds it directly, and its dispatches' barriers
    include vertex input, before and after.
  - Direct3D 12 keeps storage buffers that aren't being written readable as vertex buffers too,
    and binds its address.
  - OpenGL and OpenGL ES bind it as the instance vertex buffer; dispatches already ended with a
    barrier for vertex attributes.
  - Direct3D 11 can't make a structured buffer a vertex buffer, so each storage buffer bound so gets
    a copy, made when first bound and copied once after each dispatch.
  - The null backend checks the call.
- **The renderer draws `gpu` particle batches with the same pipelines and shader as `cpu`
  ones**, binding the module's buffer at the run's first slot. A run that wraps past the buffer's
  last slot (ADR 0079) is two draws, the second from slot 0. `particles_gpu.slang` is gone.
- **Whether a batch adds its light comes from the draw's constants** for both modules, so an
  instance's `turn.z` is unused.
- **Trails still read their points in the vertex shader**, and `gpu` on Mali GPUs with OpenGL ES
  still falls back to `cpu`.

## Measurements

The GPU particles sample on the Redmi Note 10S with Vulkan, release builds, the timeline
profiler, 1,500 frames, main against this step, alternating, three rounds:

| | Main | This step |
|---|---|---|
| Mean frame time | 22.42, 22.58, 22.65 ms | 22.57, 22.57, 22.60 ms |
| 95th percentile | 25.81, 25.82, 25.89 ms | 25.83, 25.86, 26.05 ms |

No difference. The 0.75 ms ADR 0079 measured was with every slot drawn; drawing only those that
may hold living particles took nearly all of what reading them in the vertex shader cost.

Every sample's check that draws particles or runs compute shaders, the GPU particles, particles,
compute and characters samples, passes on every PC graphics backend and WARP, the GPU particles
one drawing 37,736 particles with `gpu` on Direct3D 11's copies.

The GPU particles sample's held picture is the same, byte for byte, as main's on the A52s with
Vulkan and OpenGL ES, both with `gpu`, and on the Redmi with Vulkan, and with OpenGL ES, where it
falls back to `cpu` as before.

## Consequences

- One particle shader and pipeline for both modules, and the renderer's `gpu` batches no longer
  need vertex shaders that read storage buffers.
- `gpu` on Mali GPUs with OpenGL ES now waits only on its trails.
- Games can draw what their compute shaders write as instances.
- Every `CommandList` implementation, tests' fakes included, implements one more call.
- Direct3D 11 keeps a second copy of each storage buffer drawn as instances, and copies it after
  each dispatch, which costs a PC little.
- The `gpu` module's GPU cost on a Mali-G76 with Vulkan stays as ADR 0079 left it.
