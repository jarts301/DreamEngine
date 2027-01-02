# 0167. Upscaling

- Status: Accepted
- Date: 2026-12-29

## Context

Drawing the scene smaller than the window is the strongest setting a slow graphics card has: at two
thirds across and down, less than half the pixels are drawn. `Quality::render_scale`
([ADR 0105](0105-graphics-quality.md)) does it, and stretches the picture, which blurs every edge.
The oldest cards that PC games here aim at, from 2016 with 4 GB, need it to reach 30 frames a second
in rich scenes, and they have no hardware made for it.

## Decision

**An `upscaler` interface**, with the modules `fsr` and `null`. `runtime::Renderer` makes the one the
project lists and hands it to the renderer with `SceneRenderer::set_upscaler`. Renderers that don't
take one, `forward`, `forward_plus` and `sprites`, stretch as they did. `forward_hd` does this where
a quality draws the scene smaller than the window:

1. It draws the scene and adds up its frames, for smooth edges, at the smaller size.
2. Its tone mapping draws the finished picture into a texture, in place of the window. The colors are
   encoded as sRGB has them, which is what the next passes need: steps as large as they look.
3. The upscaler makes that as large as the window, in passes of its own.
4. The window's pass begins with the upscaler drawing its result. Debug lines, sprites and the
   interface are drawn over it at the window's full size.

**`fsr` is AMD's FidelityFX Super Resolution 1.** One pass enlarges the picture with a filter that
turns and stretches along the edge at each pixel, and one sharpens it. It needs nothing but fragment
shaders, so it works on every graphics card and all six graphics APIs. The shaders are AMD's, written
again in Slang, under its MIT license, whose text is in each file. `[upscaler] sharpness`, from 0 to
1, is 0.8 unless the project says otherwise.

## Alternatives

- **FSR 2 and later.** They add up frames while enlarging, which keeps more detail, above all from
  half the size. They need textures that compute shaders write, which `rhi` doesn't have, about eight
  passes, and more time than FSR 1 on just the cards that this is for. AMD's own code runs them on
  Direct3D 12 and Vulkan only. They come with ray tracing and `frame_generation`, in step 7 of
  [Phase 18](../roadmap.md#phase-18-third-person-games-in-rich-places), which need such textures too.
- **NVIDIA's DLSS.** Its SDK is proprietary, so it can only be a module in a game
  ([ADR 0083](0083-proprietary-sdks-in-game-modules.md)). It takes the scene before tone mapping,
  with its depth and motion, which `forward_hd` has; the interface grows by those when a module needs
  them.
- **Enlarging as frames are added up**, in the pass for temporal anti-aliasing. It may be worth it
  later, and would take nothing away from this. It came as the module `temporal`
  ([ADR 0203](0203-upscaling-over-frames.md)).
- **Upscaling in `forward` too.** Phones pay for each pass more than for pixels, and
  [ADR 0105](0105-graphics-quality.md) measured their presets as they are.

## Consequences

- Games that list no `upscaler` draw as before.
- At 3840 by 2160 on an NVIDIA RTX 5080, `fsr` takes 0.14 ms, and the sample's scene at two thirds
  with it 0.97 ms in place of 1.50 ms.
- Two more textures: one of the scene's size and one of the window's, four bytes a pixel. They exist
  only while the scene is drawn smaller.
- FSR 1 makes no detail that wasn't drawn. Below half the size, thin things break up.
- Textures are read at the smaller size's level of detail, so they are a little softer than AMD
  suggests. Changing that needs samplers that `rhi` doesn't have.
