# 0082. Buffer writes on Mali GPUs with OpenGL ES

- Status: Accepted
- Date: 2026-12-07

## Context

The OpenGL and OpenGL ES device gives each frame two buffers that it fills while recording: the
frame's vertex memory, 4 MB, where `draw_vertices`, `bind_frame_geometry` and `bind_instances`
copy what they are given, and the uniform ring, 4 MB, where `push_constants` and each pass's
constants go. Both get fresh storage at the start of the frame and are only added to, so a write
never touches a part an earlier draw reads. Both were written with `glBufferSubData`.

On the Redmi Note 10S's Mali-G76 with OpenGL ES (driver r26p0), the physics, input and interface
samples failed their GPU work every frame: the driver's debug output reported
"execution failed" from `glReadPixels` and `glFinish`, the frame came out empty, and no picture was
taken. Other samples failed the same way now and then, the shadows sample about once in two runs,
and ADR 0021 and 0060 saw `glReadPixels` fail with `GL_OUT_OF_MEMORY` there. Adreno and Xclipse
GPUs with OpenGL ES, and every GPU with Vulkan, drew these samples correctly.

The three samples have in common that they write one of the two buffers between draws of the same
render pass many times: the physics sample's debug lines are drawn in pieces of 8,192 vertices,
each copied after the last was drawn, and the interface writes constants before each of its
commands. Trying things on the Redmi:

| Change | Physics | Interface |
|---|---|---|
| None | fails | fails |
| No debug lines | works | |
| `glFinish` after every draw | works | works |
| `glFinish` before writing the vertex memory | works | fails |
| `glFinish` before writing the uniform ring | | works |
| Writing with `glMapBufferRange`, unsynchronized | fails | fails |
| `glFlush` before writing, if draws were made since the last | fails, out of memory | works |
| Both of the last two, as decided | works | works |

Writing a buffer that draws not yet sent to the GPU read made the driver fail the work, even
though the part written is one those draws never read; sending them first with `glFlush` avoids
that. And `glBufferSubData` into a buffer the GPU is still reading makes the driver copy it,
4 MB each time, until it reports that it is out of memory, which an unsynchronized map avoids.

## Decision

- **On Mali GPUs with OpenGL ES** (`GL_RENDERER` names a Mali), the device sends the draws and
  dispatches made so far to the GPU with `glFlush` before it writes the frame's vertex memory or
  the uniform ring, when any were made since the last time, and writes the part with
  `glMapBufferRange` and `GL_MAP_UNSYNCHRONIZED_BIT`, falling back to `glBufferSubData` if the
  map fails.
- **Everywhere else nothing changes**: writes stay `glBufferSubData` with no flush, since no other
  driver needed it and a flush can split a render pass on tiled GPUs.

## Measurements

On the Redmi with OpenGL ES, debug builds, the physics, input and interface samples now draw every
frame and take their pictures, which show the same as the Redmi's with Vulkan, at the display's
60 Hz. The shadows sample, which failed about once in two runs, drew all of three, and the render
demo both of two.

Main's writes had also been slowing the samples there, most likely by those copies. The lights sample on the Redmi with OpenGL ES,
debug builds, alternating main's writes with these in one session, frames counted by the
compositor over about 30 seconds each:

| Round | Main's writes | Flushed and mapped, as decided |
|---|---|---|
| 1 | 4.63 fps | 24.17 fps |
| 2 | 4.57 fps | 24.12 fps |
| 3 | 4.58 fps | 24.17 fps |

On the PC, nothing changes: every backend and WARP still match the physics, interface, input and
materials samples' references.

## Consequences

- Every sample draws on Mali GPUs with OpenGL ES, and the pictures of all three phones can be
  compared with both backends.
- Mali GPUs with OpenGL ES are about five times faster in the lights sample: the driver no longer
  copies 4 MB buffers between draws.
- Each write that follows draws costs a `glFlush` there, once a draw for most draws, since each
  writes its constants; what that costs is not separated from the gain above.
- Other buffers are filled once, when they are made, or by compute shaders, so nothing else
  needed changing.
