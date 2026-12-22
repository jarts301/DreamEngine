#pragma once

#include "dream/core/result.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime {

// The images inside a .glb file, which the build cooks (ADR 0144). The model cook tool takes them
// out, has each cooked as the model's materials use it, and puts the cooked ones in their place.
// The runtime reads the model it makes as any other, and needs none of this.

// What the materials read an image as, which decides how it is cooked.
enum class ModelImageUse : std::uint8_t {
    // A base color or emissive map: sRGB colors.
    Color,
    // Only normal maps.
    Normal,
    // Metallic, roughness or occlusion: linear data.
    Linear,
    // Both colors and data, which no one cooked image is right for.
    Mixed,
    // Nothing the engine reads.
    None,
};

struct EmbeddedImage {
    // Its glTF buffer view, which names it to replace_embedded_images.
    std::size_t view = 0;
    ModelImageUse use = ModelImageUse::None;
    // Its PNG, JPEG or KTX2 file, within the model's.
    std::span<const std::byte> file{};
    // Its name in the model, or its place there, for messages.
    std::string name{};
};

// The images `model`, a .glb file, holds, each once. Images in files of their own aren't among
// them. They refer to `model`, which must outlive them.
[[nodiscard]] core::Result<std::vector<EmbeddedImage>>
embedded_images(std::span<const std::byte> model);

struct ImageReplacement {
    std::size_t view = 0;
    // A KTX2 file.
    std::span<const std::byte> ktx2{};
};

// `model` with some of its images replaced by KTX2 files. Everything else in it, which the engine
// may not know, is kept as it is. Fails if a view isn't an image's own, such as one that overlaps
// another.
[[nodiscard]] core::Result<std::vector<std::byte>>
replace_embedded_images(std::span<const std::byte> model,
                        std::span<const ImageReplacement> replacements);

} // namespace dream::runtime
