# 0065. Light sorting stays on the CPU, for now

- Status: Accepted
- Date: 2026-12-02

## Context

`forward_plus` sorts point and spot lights into clusters of the view on the CPU each frame and
sends them to the shaders in a float texture (ADR 0037). The Lights plan's last step was to do this
on the GPU, with the compute shaders the graphics interface now has (ADR 0064). Before building it,
what the CPU sorting costs on phones was measured.

## Measurements

The lights sample, a release build, held still with all 245 of its lights in view, the most any
sample has, with Vulkan; a temporary probe timed `prepare_lights` and the texture's upload, averaged
over 300 frames:

| Phone | Sorting | Uploading | Slowest frame's sorting |
|---|---|---|---|
| Galaxy A52s (Snapdragon 778G) | 0.31 ms | 0.06 ms | 0.68 ms |
| Redmi Note 10S (Helio G95) | 1.2 ms | 0.10 ms | 3.2 ms |

On the Redmi this sample takes about 50 ms a frame, its Mali-G76 the slow part (ADR 0063), against
about 16 ms of CPU work even in a debug build. Scenes with a few dozen lights sort in a fraction of
these times.

## Decision

Light sorting stays on the CPU. On the A52s it costs a third of a millisecond at the most lights a
sample has; on the Redmi about a millisecond, which moving to the GPU would put on the part of that
phone that is already the slowest, likely making its frames longer, not shorter. The step is set
aside, not dropped: it comes back when a game needs more than the 256 lights `forward_plus` takes
in view, or a profile shows a phone held back by its CPU with many lights.

## Consequences

- No change to the engine: this records why a planned step isn't taken.
- Lights stay limited to 256 in view with `forward_plus`, and 16 with `forward`.
- What GPU sorting would need, besides the compute shaders: updating a storage buffer from the CPU
  each frame, for the lights, and fragment shaders reading the clusters from storage buffers, which
  OpenGL ES 3.1 doesn't promise but every phone checked does (ADR 0064).
