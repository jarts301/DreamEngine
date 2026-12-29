#pragma once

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

    // A few words for the log.
    [[nodiscard]] virtual std::string_view describe() const = 0;
};

} // namespace dream::upscaler
