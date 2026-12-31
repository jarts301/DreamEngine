#pragma once

#include "dream/rhi/rhi.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace dream::texture_streaming {

// Decides how sharp each texture should be right now, so that they all fit in a graphics card's
// memory (ADR 0195). It only decides: the runtime reads, decodes and swaps the textures.
//
// A texture is a chain of levels, 0 the largest and each next one half as wide and high. A texture
// in memory "from" a level has that one and all the smaller ones. The version from its kept level
// is always there, so something can be drawn before the rest has come, and a sharper one comes
// beside it.

// A texture's number, as `add` gives it. Numbers of removed textures are used again.
using TextureId = std::uint32_t;

// From now on, have the texture in memory from this level.
struct Change {
    TextureId id = 0;
    std::uint32_t from_level = 0;
};

struct Report {
    std::size_t textures = 0;
    // What the textures take, counting those on their way in place of the ones they replace.
    std::uint64_t bytes = 0;
    // What they would take if each was as sharp as the view asks.
    std::uint64_t wanted_bytes = 0;
    // How many levels blurrier than the view asks they have to be, to fit. 0 when all fit.
    std::uint32_t levels_short = 0;
    // How many changes were asked for and haven't been answered.
    std::uint32_t loading = 0;
};

class TextureStreamer {
public:
    static constexpr std::string_view k_module_interface = "texture_streaming";

    virtual ~TextureStreamer() = default;

    // Whether it streams at all. When false, textures load whole, as without this module, and
    // nothing else is called.
    [[nodiscard]] virtual bool streams() const noexcept = 0;

    // A texture that is in memory from `kept_level`. `whole` describes it with every level.
    [[nodiscard]] virtual TextureId add(const rhi::TextureDesc& whole,
                                        std::uint32_t kept_level) = 0;
    virtual void remove(TextureId id) = 0;

    // Something drawn this frame shows the texture so that `texels` along its longer side would
    // give each pixel one of its own. May be called several times in a frame: the most counts.
    // `in_view` is false for what the camera could see by turning.
    virtual void need(TextureId id, float texels, bool in_view) = 0;

    // Once a frame, after the frame's needs. `seconds` is since the last call, and `budget_bytes`
    // is what all the textures may take. What it returns is valid until the next call. With 0
    // seconds and no needs since, it goes on with the last ones.
    [[nodiscard]] virtual std::span<const Change> update(double seconds,
                                                         std::uint64_t budget_bytes) = 0;

    // The answer to each change, frames later or at once: the texture is now in memory from there,
    // or can't be. One that can't is left as it is from then on.
    virtual void arrived(TextureId id) = 0;
    virtual void failed(TextureId id) = 0;

    [[nodiscard]] virtual Report report() const = 0;
};

} // namespace dream::texture_streaming
