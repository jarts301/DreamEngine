#pragma once

#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/renderer/scene_renderer.h"
#include "dream/rhi/rhi.h"
#include "dream/texture_decoder/texture_decoder.h"
#include "dream/texture_streaming/texture_streaming.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

class VirtualFileSystem;

// Does the work of texture streaming (ADR 0195): a texture_streaming module decides how sharp each
// of the models' textures should be, and this reads, decodes and swaps them. A model's own textures
// are the small versions, which are always there, and sharper ones take their place in the
// materials as they come.

// The [texture_streaming] table of a project's configuration:
//
//     [texture_streaming]
//     budget_mb = 0       # What the textures may take, or 0 for half of the card's memory.
//     smallest = 256      # The longer side of the version that is always there, at least.
//     sharpness = 1.0     # 2 asks for textures twice as sharp, and 0.5 for half.
//     keep_whole = []     # Models whose textures aren't streamed: ["models/hero.glb"].
//     wait = false        # Waits for each change, for pictures that must always be the same.
struct TextureStreamingOptions {
    std::uint64_t budget_bytes = 0;
    std::uint32_t smallest = 256;
    float sharpness = 1.0f;
    std::vector<std::string> keep_whole;
    bool wait = false;
};
[[nodiscard]] core::Result<TextureStreamingOptions>
read_texture_streaming_options(const core::Config& config);

// Where the levels of a texture that is in memory in part are.
struct StreamedImage {
    // With every level, in the format it has on the device.
    rhi::TextureDesc whole;
    // The version that is always there starts at this one.
    std::uint32_t kept_level = 0;
    // How many bytes of the file hold each level and the smaller ones.
    std::vector<std::uint64_t> file_bytes;
    // Its file, or a model's with the texture inside, from `offset` on.
    std::string path;
    std::uint64_t offset = 0;
};

// The level that a texture's small version starts at: the smallest whose longer side is at least
// `smallest` and that is whole 4x4 blocks, as all larger ones must be. 0 for a texture that isn't
// worth streaming.
[[nodiscard]] std::uint32_t kept_level_of(const rhi::TextureDesc& whole, std::uint32_t smallest);

// The number of a texture being streamed, or none.
inline constexpr std::uint32_t k_not_streamed = 0xFFFFFFFF;

// The numbers of a material's textures: base color, normal, metallic and roughness, occlusion and
// emission.
using StreamedMaterial = std::array<std::uint32_t, 5>;

class StreamedTextures {
    struct State;

public:
    // Keeps a texture streamed while it lives. Only the main thread may let go of one.
    class Ticket {
    public:
        Ticket(Ticket&& other) noexcept = default;
        Ticket& operator=(Ticket&&) = delete;
        ~Ticket();

        [[nodiscard]] std::uint32_t number() const noexcept {
            return m_number;
        }

    private:
        friend class StreamedTextures;
        Ticket(std::weak_ptr<State> state, std::uint32_t number)
            : m_state(std::move(state)), m_number(number) {}

        std::weak_ptr<State> m_state;
        std::uint32_t m_number = 0;
    };

    // All of these must outlive it. It reads and decodes on a thread of its own.
    StreamedTextures(rhi::Device& device, texture_decoder::TextureDecoder& decoder,
                     const VirtualFileSystem& files,
                     std::unique_ptr<texture_streaming::TextureStreamer> streamer,
                     TextureStreamingOptions options);
    ~StreamedTextures();
    StreamedTextures(const StreamedTextures&) = delete;
    StreamedTextures& operator=(const StreamedTextures&) = delete;

    [[nodiscard]] const TextureStreamingOptions& options() const noexcept;
    // Whether the textures of the model at `path` are streamed. Any thread may ask.
    [[nodiscard]] bool streams(std::string_view path) const;

    // Streams a texture whose small version is in memory.
    [[nodiscard]] Ticket add(StreamedImage image);

    // Whether a ticket is one of this object's, and not of one from before.
    [[nodiscard]] bool gave(const Ticket& ticket) const noexcept;

    // Puts the sharper versions that are in memory in a material.
    void use(const StreamedMaterial& textures, renderer::MeshMaterial& material) const;
    // Something drawn has this material, and needs `texels` along the longer side of its textures
    // for each pixel to have one of its own.
    void need(const StreamedMaterial& textures, float texels, bool in_view);

    // Between frames: puts what has come in place, and asks for more.
    void update(double seconds);

    [[nodiscard]] texture_streaming::Report report() const;
    // What the textures may take now.
    [[nodiscard]] std::uint64_t budget_bytes() const noexcept;

private:
    std::shared_ptr<State> m_state;
};

} // namespace dream::runtime
