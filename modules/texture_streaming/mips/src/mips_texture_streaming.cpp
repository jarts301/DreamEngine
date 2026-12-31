// Streams textures by their levels (ADR 0195). Each frame it works out which level of each texture
// gives every pixel a texel of its own. While all of them fit in the budget, textures only become
// sharper, and those no longer needed stay, as they may be needed again. When there is no room, it
// first takes back what the view doesn't need, longest unneeded first. When even what the view
// needs doesn't fit, all become blurrier together, level by level, those out of view one level
// more.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/texture_streaming/texture_streaming.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace texture_streaming;

// How many changes may be on their way at once, so that the nearest come soon even as many wait.
constexpr std::uint32_t k_most_loading = 4;
// Textures become sharper together only once they would fit in this much of the budget. Otherwise
// they would go back and forth as the camera moves a little.
constexpr double k_room_to_sharpen = 0.9;

class MipsTextureStreamer final : public TextureStreamer {
public:
    bool streams() const noexcept override {
        return true;
    }

    TextureId add(const rhi::TextureDesc& whole, std::uint32_t kept_level) override {
        Texture texture;
        texture.used = true;
        texture.kept = std::min(kept_level, std::max(whole.mip_levels, 1u) - 1);
        texture.level = texture.kept;
        texture.coming = texture.kept;
        texture.wanted = texture.kept;
        texture.longer_side = static_cast<float>(std::max(whole.width, whole.height));
        // What it takes from each level on, beside the version that stays.
        texture.bytes.resize(std::size_t{texture.kept} + 1);
        std::uint64_t total = 0;
        for (std::uint32_t level = std::max(whole.mip_levels, 1u); level-- > 0;) {
            total += rhi::texture_level_bytes(whole.format, rhi::mip_size(whole.width, level),
                                              rhi::mip_size(whole.height, level));
            if (level <= texture.kept) {
                texture.bytes[level] = total;
            }
        }
        for (std::uint32_t level = 0; level < texture.kept; ++level) {
            texture.bytes[level] += texture.bytes[texture.kept];
        }
        const auto free = std::ranges::find(m_textures, false, &Texture::used);
        if (free != m_textures.end()) {
            *free = std::move(texture);
            return static_cast<TextureId>(free - m_textures.begin());
        }
        m_textures.push_back(std::move(texture));
        return static_cast<TextureId>(m_textures.size() - 1);
    }

    void remove(TextureId id) override {
        if (id < m_textures.size()) {
            m_textures[id] = {};
        }
    }

    void need(TextureId id, float texels, bool in_view) override {
        if (id >= m_textures.size() || !m_textures[id].used) {
            return;
        }
        Texture& texture = m_textures[id];
        // What is in view counts for more than what isn't, however close that is.
        if (in_view && !texture.in_view) {
            texture.texels = 0.0f;
        }
        if (in_view || !texture.in_view) {
            texture.texels = std::max(texture.texels, texels);
        }
        texture.in_view = texture.in_view || in_view;
        m_needs = true;
    }

    std::span<const Change> update(double seconds, std::uint64_t budget_bytes) override {
        m_changes.clear();
        const bool same = seconds <= 0.0 && !m_needs;
        m_needs = false;
        for (Texture& texture : m_textures) {
            if (!texture.used || same) {
                continue;
            }
            texture.wanted = wanted_level(texture);
            texture.shown = texture.in_view;
            texture.unneeded_for = texture.texels > 0.0f ? 0.0 : texture.unneeded_for + seconds;
            texture.texels = 0.0f;
            texture.in_view = false;
        }
        choose_shortfall(budget_bytes);

        std::uint64_t used = 0;
        std::uint32_t loading = 0;
        for (const Texture& texture : m_textures) {
            if (texture.used) {
                used += texture.bytes[texture.coming];
                loading += texture.loading ? 1 : 0;
            }
        }
        // More than fits, such as after the budget became smaller.
        if (used > budget_bytes) {
            make_room(used - budget_bytes, used, loading);
        }

        m_order.clear();
        for (TextureId id = 0; id < m_textures.size(); ++id) {
            const Texture& texture = m_textures[id];
            if (texture.used && !texture.loading && !texture.stuck &&
                target(texture, m_levels_short) < texture.level) {
                m_order.push_back(id);
            }
        }
        // What is in view first, then the blurriest.
        std::ranges::stable_sort(m_order, {}, [&](TextureId id) {
            const Texture& texture = m_textures[id];
            return std::make_tuple(!texture.shown, target(texture, m_levels_short) -
                                                       static_cast<std::int64_t>(texture.level));
        });
        for (const TextureId id : m_order) {
            if (loading >= k_most_loading) {
                break;
            }
            Texture& texture = m_textures[id];
            const std::uint32_t to = target(texture, m_levels_short);
            const std::uint64_t more = texture.bytes[to] - texture.bytes[texture.level];
            if (used + more > budget_bytes) {
                make_room(used + more - budget_bytes, used, loading);
            }
            if (used + more > budget_bytes || loading >= k_most_loading) {
                break;
            }
            used += more;
            ask(id, to, loading);
        }
        return m_changes;
    }

    void arrived(TextureId id) override {
        if (id < m_textures.size() && m_textures[id].loading) {
            m_textures[id].level = m_textures[id].coming;
            m_textures[id].loading = false;
        }
    }

    void failed(TextureId id) override {
        if (id < m_textures.size() && m_textures[id].loading) {
            m_textures[id].coming = m_textures[id].level;
            m_textures[id].loading = false;
            m_textures[id].stuck = true;
        }
    }

    Report report() const override {
        Report report;
        report.levels_short = m_levels_short;
        for (const Texture& texture : m_textures) {
            if (texture.used) {
                ++report.textures;
                report.bytes += texture.bytes[texture.coming];
                report.wanted_bytes += texture.bytes[texture.wanted];
                report.loading += texture.loading ? 1 : 0;
            }
        }
        return report;
    }

private:
    struct Texture {
        bool used = false;
        // In memory from here, and from where once what is on its way has come.
        std::uint32_t level = 0;
        std::uint32_t coming = 0;
        bool loading = false;
        // Its last change failed.
        bool stuck = false;
        std::uint32_t kept = 0;
        std::uint32_t wanted = 0;
        float longer_side = 1.0f;
        // From each level on, up to the kept one.
        std::vector<std::uint64_t> bytes;
        // This frame's needs, so far.
        float texels = 0.0f;
        bool in_view = false;
        // Whether the last frame had it in view.
        bool shown = false;
        double unneeded_for = 0.0;
    };

    static std::uint32_t wanted_level(const Texture& texture) {
        if (!(texture.texels > 0.0f)) {
            return texture.kept;
        }
        // Rounded so that there are enough texels rather than too few.
        const float level = std::floor(std::log2(texture.longer_side / texture.texels));
        return static_cast<std::uint32_t>(
            std::clamp(level, 0.0f, static_cast<float>(texture.kept)));
    }

    // Where a texture should be from when all are `levels_short` levels blurrier than wanted.
    static std::uint32_t target(const Texture& texture, std::uint32_t levels_short) {
        const std::uint32_t more = levels_short > 0 && !texture.shown ? 1 : 0;
        return std::min(texture.wanted + levels_short + more, texture.kept);
    }

    void choose_shortfall(std::uint64_t budget_bytes) {
        const auto fits = [&](std::uint32_t levels_short, double budget) {
            double total = 0.0;
            bool smallest = true;
            for (const Texture& texture : m_textures) {
                if (texture.used) {
                    // One that is stuck takes what it takes.
                    const std::uint32_t level =
                        texture.stuck ? texture.level : target(texture, levels_short);
                    total += static_cast<double>(texture.bytes[level]);
                    smallest = smallest && level == texture.kept;
                }
            }
            return total <= budget || smallest;
        };
        const auto budget = static_cast<double>(budget_bytes);
        constexpr std::uint32_t k_most_levels = 16;
        while (m_levels_short < k_most_levels && !fits(m_levels_short, budget)) {
            ++m_levels_short;
        }
        while (m_levels_short > 0 && fits(m_levels_short - 1, budget * k_room_to_sharpen)) {
            --m_levels_short;
        }
    }

    // Has textures that are sharper than they need to be give memory back, until `needed` bytes
    // are free, or there are no more.
    void make_room(std::uint64_t needed, std::uint64_t& used, std::uint32_t& loading) {
        m_sharper.clear();
        for (TextureId id = 0; id < m_textures.size(); ++id) {
            const Texture& texture = m_textures[id];
            if (texture.used && !texture.loading && !texture.stuck &&
                target(texture, m_levels_short) > texture.level) {
                m_sharper.push_back(id);
            }
        }
        std::ranges::stable_sort(m_sharper, std::greater{}, [&](TextureId id) {
            return std::make_tuple(!m_textures[id].shown, m_textures[id].unneeded_for);
        });
        std::uint64_t freed = 0;
        for (const TextureId id : m_sharper) {
            if (freed >= needed || loading >= k_most_loading) {
                return;
            }
            const Texture& texture = m_textures[id];
            const std::uint32_t to = target(texture, m_levels_short);
            const std::uint64_t less = texture.bytes[texture.level] - texture.bytes[to];
            freed += less;
            used -= less;
            ask(id, to, loading);
        }
    }

    void ask(TextureId id, std::uint32_t level, std::uint32_t& loading) {
        m_textures[id].coming = level;
        m_textures[id].loading = true;
        ++loading;
        m_changes.push_back(Change{.id = id, .from_level = level});
    }

    std::vector<Texture> m_textures;
    std::vector<Change> m_changes;
    // Reused every frame.
    std::vector<TextureId> m_order;
    std::vector<TextureId> m_sharper;
    // Whether anything was needed since the last update.
    bool m_needs = false;
    std::uint32_t m_levels_short = 0;
};

core::Result<std::unique_ptr<TextureStreamer>> create(const core::Config& /*config*/) {
    return std::unique_ptr<TextureStreamer>{std::make_unique<MipsTextureStreamer>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_texture_streaming_mips(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<TextureStreamer>{.name = "mips", .create = &create});
}

} // namespace dream::modules
