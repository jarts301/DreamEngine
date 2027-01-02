#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/result.h"
#include "dream/platform/event.h"
#include "dream/rhi/rhi.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace dream::frame_generation {

// Reads one of the game's files, such as "assets:/shaders/midway_draw.frag.spv".
using FileReader = std::function<core::Result<std::vector<std::byte>>(std::string_view path)>;

// A frame of the 3D scene, and the one before it.
struct Frame {
    // The finished pictures, as large as the window and in an sRGB format, without the interface.
    rhi::TextureHandle color;
    rhi::TextureHandle last_color;
    platform::SurfaceSize size;
    // Depth32Float: 0 at the near plane, 1 at the far one and where nothing was drawn.
    rhi::TextureHandle depth;
    // In x and y, how far each pixel's surface is from where it was in the last frame, in shares of
    // the screen, to the right and down: add it to a pixel's place to find it there. An x above 100
    // where nothing was drawn.
    rhi::TextureHandle motion;
    // Of the depth and the motion, which may be smaller than the pictures.
    platform::SurfaceSize scene_size;
    // From this frame's clip space to the last one's: where the camera's own movement takes what
    // stands still.
    core::Mat4 clip_to_last;
    // The camera's planes, in meters.
    float z_near = 0.1f;
    float z_far = 1000.0f;
    // The last frame has nothing to do with this one, as after a cut: `last_color` holds nothing.
    bool starts_over = false;
};

// Makes a picture between two frames, for a screen that shows more pictures than the graphics card
// draws (ADR 0204). The renderer gives it each frame, and shows what it made before the frame
// itself, with the interface drawn over both. Movement looks smoother, but the game answers no
// sooner: a frame waits for the picture before it.
//
// Only some renderers use one, such as 'forward_hd'. A project lists it as any other module, and
// runtime::Renderer makes it and gives it to the renderer.
class FrameGenerator {
public:
    static constexpr std::string_view k_module_interface = "frame_generation";

    virtual ~FrameGenerator() = default;

    // Called once, before anything else, with the device it draws with for the rest of its life,
    // which outlives it. An error where it can make no pictures, such as when the device lacks
    // what it needs.
    [[nodiscard]] virtual core::Result<void> start(rhi::Device& device) = 0;

    // Loads its shaders, after start, and again whenever those files change, between frames. A
    // failure keeps what it had before.
    [[nodiscard]] virtual core::Result<void> load_shaders(const FileReader& read_file) = 0;

    // Gets ready for the picture between the last frame and this one, in passes of its own, between
    // the renderer's. Called for every frame, also one that starts over. False when there is no
    // such picture, in which case don't call draw: only the frame itself is shown.
    virtual bool generate(rhi::CommandList& commands, const Frame& frame) = 0;

    // Draws the picture over the whole of the pass begun, which is as large as the frame's: into
    // the window, or an Rgba8Srgb target, without depth. Reads the frame given to generate.
    virtual void draw(rhi::CommandList& commands, std::optional<rhi::TextureFormat> target) = 0;

    // A few words for the log.
    [[nodiscard]] virtual std::string_view describe() const = 0;
};

} // namespace dream::frame_generation
