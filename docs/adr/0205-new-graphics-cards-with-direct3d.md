# 0205. New graphics cards with Direct3D

- Status: Accepted
- Date: 2027-01-01

## Context

Mesh shaders ([ADR 0194](0194-mesh-shaders.md)), rays ([ADR 0200](0200-ray-scenes.md)) and frames of two
pictures ([ADR 0204](0204-frame-generation.md)) came to `rhi` with Vulkan only. A game that runs with
Direct3D 12, because the player's Vulkan driver is missing or broken or the developer prefers it, had none of them on
the same card.

Two things stood in the way. All Direct3D shaders here are compiled for shader model 5
([ADR 0013](0013-directx-and-shader-formats.md)), by a compiler that every Windows has, and mesh shaders and
rays need model 6.5, another compiler and another file format. And Direct3D 12 lets a program draw only
into the window's next buffer, and only from the queue that the window was made with, so the way that
Vulkan shows two pictures doesn't carry over.

## Decision

**A shader can have a newer form.** A graphics module may name a second format in its `CMakeLists.txt`, with
`NEWER_SHADER_SUFFIX`, `NEWER_SHADER_TARGET` and `NEWER_SHADER_PROFILE`, and
`Device::newer_shader_file_suffix` says how its files end. Shaders that trace rays (`_rays`, `_rays_compute`) and those
that draw clusters (`_clusters`) are compiled only to it. For `directx12` it is `.dxil`, shader model 6.5;
for `vulkan`, SPIR-V 1.4 with the same ending as the others. All the rest stays `.dxbc`.

**A pipeline has one form.** Direct3D 12 takes no pipeline of old and new shaders together, so the
few fragment shaders that are drawn behind mesh shaders are compiled to both.

**The compiler comes from the Windows SDK,** which a build for Windows needs anyway: `dxcompiler.dll`, with
`dxil.dll` beside it, which signs the shaders. CMake looks for the newest, or takes `DREAM_DXC`. Nothing of it goes
into the game. Only a game that lists `directx12` and `forward_hd` needs it.

**Rays and mesh shaders work through the same interface** as with Vulkan, on cards with ray tracing tier 1.1 and mesh shader
tier 1. The ray scene, the materials it reads, and the tables of every texture and buffer get places of their own in
the root signature, and only where the project has `rhi.ray_tracing = true`. Everything else keeps the one it had.

**Direct3D 12 shows two pictures with a queue of its own.** While frames have two, the window belongs to
a second queue of high priority. Frames are drawn into textures, and a thread copies each to the window's next
buffer when it is its turn. The second is copied right after the first is shown, so that when it is due nothing is
left to draw.

**Direct3D 11 does it with a second device** on the same card. A device there has one queue and takes its
commands from one thread at a time, and both are busy with the next frame. The second only copies and shows,
from textures that the two share, and a fence tells each when the other is done. This needs Windows 10 1703 or
newer. Without it, frames have one picture, and the log says so.

**The pace is shared.** `PairPresenter` and `PairPacer`, in `dream/rhi/pair_pacer.h`, are the thread and the clock of all
three.

## Alternatives

- **All Direct3D 12 shaders in the newer form.** One form in place of two, but then `directx12` no longer shares
  its files with `directx`, every game needs the newer compiler, and cards that lack model 6 can't run it at all.
- **The newer compiler through vcpkg.** It is a large download to get what the Windows SDK has.
- **Rays in Direct3D 11.** It has none, nor mesh shaders. Such cards run Direct3D 12 as well, so a game lists
  that first.
- **The second picture shown from the drawing queue,** in Direct3D 12. It waits until the card has drawn the next frame, and so comes
  out with it.

## Consequences

- The `ray_tracing`, `nature` and `texture_streaming` samples have checks for both APIs, against the same
  reference pictures. Direct3D 12's differ from them in no more than 0.01% of the pixels. So do two that
  were drawn by WARP, Windows' own software device, which has rays and mesh shaders in Windows 11: the courtyard by rays, and
  the hills in clusters.
- On an NVIDIA RTX 5080 at 3840 by 2160, the sample's closed room with all rays takes 8.7 ms with Direct3D 12 and
  8.6 with Vulkan.
- On a visible window and a screen of 75 Hz, each picture came on screen exactly one refresh after the one before,
  by Windows' own count, with both Direct3D 11 and 12. The same with the card busy for 22 of every 27 ms, at 3840 by 2160. With
  a frame of 29 ms, which is too much for that, about one picture in twelve waited for a second refresh, made ones as often as
  real ones. With vsync off, the time between two varied by less than 1 ms.
- The textures for frames of two pictures take memory: 127 MB at 3840 by 2160 with Direct3D 12 and 190 MB with
  Direct3D 11, and two more of the window's buffers. Only while frame generation is on.
- A build of `forward_hd` for `directx12` now needs a Windows SDK of 10.0.20348 or newer. Every Visual Studio 2022
  installs one.
- Direct3D 12's debug layer, which checks how a program uses it, has nothing to say about the samples' checks. Nor has its
  slower check of what shaders read, for rays, clusters and frames of two pictures. Windows can have a layer of another version than its
  Direct3D, as after adding Graphics Tools and until the next update, and then makes no device with it. A debug build now goes
  on without the layer there, and the log says so.
- No AMD or Intel card has been tried.
- Metal has neither rays, mesh shaders nor frames of two pictures here yet.
