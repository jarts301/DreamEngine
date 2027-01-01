# 0071. Skinned joints once per frame

- Status: Accepted
- Date: 2026-12-03

## Context

The forward renderer sent each skinned part's joints with each of its draws, through the per-draw
uniform block (ADR 0036): 48 bytes a joint, again in the scene's pass and in every shadow cascade
and light view the part fell in. Since each part read its joints from that block, no two skinned
parts could share a draw. A crowd of a
hundred characters sharing one mesh cost a hundred draws per pass, each with up to 12 KB of
uniforms, where a hundred rocks sharing a mesh cost one.

All eight texture slots of the lit pass are in use. Slot 1 holds the lights' texture
(`Rgba32Float`, 256 texels wide, 32 rows), rewritten each frame before any pass. Every backend
binds textures to the vertex stage as well, and updates whole rows of a dynamic texture from any
row on. A texture can't grow cheaply: on Vulkan, destroying one waits for the device to go idle.

## Decision

- **The lights' texture holds the frame's joints below the lights.** It gains
  `ceil(max_skinned_joints * 3 / 256)` rows after its 32. Each frame, after the lights, the
  renderer writes each skinned pose once, three texels a joint (the rows of a 3x4 matrix, as
  before), and updates only the rows used, in a second `update_texture` from row 32.
- **Poses are matched by their matrices' address.** The runtime gives every part of one skin the
  same span, and every character at rest its model's rest pose, so parts sharing a pose share its
  texels.
- **Each instance carries where its pose starts** in its model matrix's first column's w, which an
  affine transform leaves 0. The skinned shaders read it there, as the texel count from the
  texture's start, and take the column's xyz alone for the position. Shaders that aren't skinned
  are unchanged; their w stays 0.
- **Skinned parts batch** like any other: the draw key tells skinned from not, since their
  pipelines differ, but no longer each part from the next. `FrameStats::skinned` counts parts, as
  before.
- **The shadow pass binds the lights' texture** at slot 1 when there are joints, for skinned
  casters. Skinned parts still keep light views out of the shadow cache (ADR 0061).
- **`renderer.max_skinned_joints`**, 8192 by default, from 256 to 16384, sets the room. 16384
  joints are 192 rows, 768 KB a frame: an update must fit Direct3D 12's 1 MB upload chunks, and
  Vulkan's comes out of the frame's 4 MB of vertex memory. A pose that doesn't fit is left out,
  with its parts, and the log says so once.
- **`set_draw_uniforms` stays** in the graphics interface; the forward renderer no longer uses it.
- **The characters sample** takes `[demo] crowd = N`: N more walkers stepping in place in rows
  behind the oval, their root motion only reported, without dust or sound.

## Checks

- A module test draws three skinned parts sharing a mesh, two sharing a pose: one draw of three
  instances, no per-draw block, one texture update of one row from row 32 holding the two poses,
  and each instance's w where its pose starts. Another fills a room of 256 joints: the pose that
  doesn't fit isn't drawn, the part that isn't skinned is, and the setting's bounds are checked.
- The characters, animation and render demo pictures match on Vulkan, Direct3D 11 and 12, OpenGL,
  OpenGL ES and WARP, unchanged. With `[demo] crowd = 100`, 103 walkers are drawn in 11 draw
  calls, as many as the sample's 3 walkers alone, and the picture is the same as before the
  change, pixel for pixel. The characters report now gives `calls=`.
- Release builds of the sample with a crowd of 100, before and after, alternated three times in
  one session, 900 frames each, means of the profiler's means:

  | Phone, API | CPU work per frame | Frame time | GPU time |
  |---|---|---|---|
  | Galaxy A52s, Vulkan | 2.45 → 2.09 ms | 8.45 → 8.30 ms | 8.45 → 8.12 ms |
  | Galaxy A52s, OpenGL ES | 40.3 → 6.2 ms | 41.2 → 11.4 ms | not measured |
  | Redmi Note 10S, Vulkan | 5.5 → 4.6 ms | 18.5 → 18.2 ms | not measured |

  On OpenGL ES, sending a block of joints per draw was most of the frame. The Redmi is held by its
  GPU, which the crowd's pixels keep busy either way.
- The characters and animation samples' pictures on the A52s and the Redmi, with Vulkan and
  OpenGL ES, show the crowd posed as on the PC.

## Consequences

- A crowd sharing a mesh and a material costs a few draws per pass, not one per character per
  part, and its joints cross to the GPU once a frame.
- Each skinned vertex reads twelve texels instead of a uniform block: a texture fetch per joint row.
- Room for joints is fixed when the renderer starts; a game with more than 8192 joints on screen
  raises the setting, up to 16384. Past that, posing far characters less often, or sharing poses
  between them, would be next.
- Clips built at build time, inverse kinematics, blend trees and morph targets remain later steps.
  ADR 0198 adds morph targets.
