#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/platform/event.h"
#include "dream/rhi/rhi.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace dream::upscaler {

// Reads one of the game's files, such as "assets:/shaders/fsr_enlarge.frag.spv".
using FileReader = std::function<core::Result<std::vector<std::byte>>(std::string_view path)>;

// A finished picture of the 3D scene, smaller than the window.
struct Picture {
    // Colors from 0 to 1 in Rgba8Unorm, encoded as sRGB has them, by which steps are as far apart
    // as they look. Tone-mapped, with its edges already smoothed: what they are when they aren't,
    // an upscaler makes larger too.
    rhi::TextureHandle color;
    platform::SurfaceSize size;
};

// One frame of the 3D scene as it was drawn, smaller than the window, for an upscaler that adds up
// frames (ADR 0203). Each is moved on screen by another fraction of a pixel.
struct Scene {
    // Colors as light has them, which can be above 1, before bloom and tone mapping.
    rhi::TextureHandle color;
    // Depth32Float: 0 at the near plane, 1 at the far one and where nothing was drawn.
    rhi::TextureHandle depth;
    // In x and y, how far each pixel's surface is from where it was in the last frame, in shares of
    // the screen, to the right and down: add it to a pixel's place to find it there. Without what
    // `jitter` moved. An x above 100 where nothing was drawn.
    rhi::TextureHandle motion;
    // Of all three.
    platform::SurfaceSize size;
    // How far this frame was moved, in pixels of the scene, to the right and down: what is at a
    // place without it was drawn at that place and this.
    core::Vec2 jitter;
    // From this frame's clip space to the last one's, neither with its jitter: where the camera's
    // own movement takes what stands still.
    core::Mat4 clip_to_last;
    // The camera's planes, in meters.
    float z_near = 0.1f;
    float z_far = 1000.0f;
    // The last frame has nothing to do with this one, as after a cut.
    bool starts_over = false;
};

// Makes the scene's picture as large as the window with less lost than by stretching it, so a
// graphics card can draw fewer pixels (ADR 0167). The renderer draws the scene smaller by
// renderer::Quality::render_scale, gives it the picture, and draws the interface over what it made.
//
// Only some renderers use one, such as 'forward_hd'. A project lists it as any other module, and
// runtime::Renderer makes it and gives it to the renderer.
class Upscaler {
public:
    static constexpr std::string_view k_module_interface = "upscaler";

    virtual ~Upscaler() = default;

    // Called once, before anything else, with the device it draws with for the rest of its life,
    // which outlives it. An error where the device can't do what it needs.
    [[nodiscard]] virtual core::Result<void> start(rhi::Device& device) = 0;

    // Loads its shaders, after start, and again whenever those files change, between frames. A
    // failure keeps what it had before.
    [[nodiscard]] virtual core::Result<void> load_shaders(const FileReader& read_file) = 0;

    // Records its passes into textures of its own, between the renderer's. False when it makes
    // nothing of this picture, in which case don't call draw: the renderer stretches it.
    virtual bool upscale(rhi::CommandList& commands, const Picture& picture,
                         platform::SurfaceSize output) = 0;

    // Draws what upscale made over the whole of the pass begun, which is as large as the output
    // asked for: into the window, or a target of this format, one of the sRGB ones, without depth.
    virtual void draw(rhi::CommandList& commands, std::optional<rhi::TextureFormat> target) = 0;

    // An optional capability (ADR 0203): whether it takes the scene with add_up, in the place of
    // the renderer's own temporal anti-aliasing, and not a finished picture. A renderer that can't
    // give it that calls upscale.
    [[nodiscard]] virtual bool adds_up_frames() const {
        return false;
    }

    // Adds this frame to those before it, in passes of its own, and returns what they add up to: a
    // texture as large as `output`, with colors as `scene.color` has them, which stays the
    // upscaler's and holds until the next call. An invalid handle when it makes nothing of it.
    virtual rhi::TextureHandle add_up(rhi::CommandList& commands, const Scene& scene,
                                      platform::SurfaceSize output) {
        (void)commands;
        (void)scene;
        (void)output;
        return {};
    }

    // A few words for the log.
    [[nodiscard]] virtual std::string_view describe() const = 0;
};

} // namespace dream::upscaler
