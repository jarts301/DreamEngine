# 0189. Draws whose numbers are in a buffer

- Status: Accepted
- Date: 2026-12-31

## Context

A draw's count of copies came from the processor. If a compute shader chooses what to draw, only the
graphics card knows how many there are, and reading the count back takes frames.

## Decision

**`CommandList::draw_indexed_indirect` reads a draw's five numbers from a storage buffer,** as
`rhi::DrawIndexedArguments` lays them out, which is how every graphics API does. A compute shader writes them in
the same frame, and each backend waits for it.

**`Device::supports_indirect_draws` says whether it works.** It does with Vulkan, Direct3D 12 and 11, OpenGL
and OpenGL ES, Metal on graphics cards from 2015 on, and `null`. By default a backend has none, so
backends outside the engine still compile.

**Copies always start at the first one bound.** OpenGL ES and older cards can't start elsewhere, so a
renderer binds the instance buffer from where the copies are.

## Alternatives

- **Many draws in one call.** Faster with thousands of draws, but OpenGL ES and Direct3D 11 lack it, and the
  engine draws dozens this way.
- **A new kind of buffer** for the numbers. Storage buffers do, except in Direct3D 11, whose backend copies the
  numbers over.

## Consequences

- What is drawn this way isn't known on the processor, so `FrameStats` counts what was considered.
- The Metal backend has it too, but nobody has drawn with it yet, as that needs a Mac.
