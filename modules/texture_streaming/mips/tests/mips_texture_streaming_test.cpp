#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/texture_streaming/texture_streaming.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_texture_streaming_mips(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::texture_streaming;

namespace {

constexpr std::uint64_t k_plenty = std::uint64_t{1} << 40;

std::unique_ptr<TextureStreamer> make_streamer() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_texture_streaming_mips(registry).has_value());
    const std::vector<std::string> names{"mips"};
    auto created = registry.create<TextureStreamer>(names, core::Config::parse("").value());
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

// 1024x1024, in memory from its level of 64.
constexpr std::uint32_t k_kept = 4;
rhi::TextureDesc square() {
    return {.width = 1024,
            .height = 1024,
            .format = rhi::TextureFormat::Bc7Srgb,
            .mip_levels = 11,
            .generate_mipmaps = false};
}

// What one takes from a level on, beside the version that stays.
std::uint64_t bytes_from(std::uint32_t level) {
    const auto chain = [](std::uint32_t first) {
        std::uint64_t total = 0;
        for (std::uint32_t at = first; at < 11; ++at) {
            total += rhi::texture_level_bytes(rhi::TextureFormat::Bc7Srgb, rhi::mip_size(1024, at),
                                              rhi::mip_size(1024, at));
        }
        return total;
    };
    return chain(k_kept) + (level < k_kept ? chain(level) : 0);
}

// Gives the same needs until nothing more changes, and says where each texture then is from.
struct Need {
    float texels = 0.0f;
    bool in_view = true;
};
std::vector<std::uint32_t> settle(TextureStreamer& streamer, std::vector<std::uint32_t> levels,
                                  const std::vector<Need>& needs, std::uint64_t budget) {
    for (int frame = 0; frame < 100; ++frame) {
        for (TextureId id = 0; id < needs.size(); ++id) {
            if (needs[id].texels > 0.0f) {
                streamer.need(id, needs[id].texels, needs[id].in_view);
            }
        }
        const std::vector<Change> changes = [&] {
            const std::span<const Change> asked = streamer.update(1.0 / 60.0, budget);
            return std::vector<Change>(asked.begin(), asked.end());
        }();
        CHECK(streamer.report().bytes <= budget);
        if (changes.empty()) {
            return levels;
        }
        for (const Change& change : changes) {
            REQUIRE(change.id < levels.size());
            CHECK(change.from_level != levels[change.id]);
            levels[change.id] = change.from_level;
            streamer.arrived(change.id);
        }
    }
    FAIL("It never settles");
    return levels;
}

} // namespace

TEST_CASE("mips has each texture as sharp as the view needs (ADR 0195)") {
    const auto streamer = make_streamer();
    CHECK(streamer->streams());
    std::vector<std::uint32_t> levels;
    for (TextureId id = 0; id < 5; ++id) {
        CHECK(streamer->add(square(), k_kept) == id);
        levels.push_back(k_kept);
    }
    // One texel for each pixel, or a little more; never past the largest, nor under the kept one.
    levels =
        settle(*streamer, levels, {{1024.0f}, {500.0f}, {90000.0f}, {10.0f}, {0.0f}}, k_plenty);
    CHECK(levels == std::vector<std::uint32_t>{0, 1, 0, k_kept, k_kept});
    const Report report = streamer->report();
    CHECK(report.textures == 5);
    CHECK(report.bytes == 2 * bytes_from(0) + bytes_from(1) + 2 * bytes_from(k_kept));
    CHECK(report.wanted_bytes == report.bytes);
    CHECK(report.levels_short == 0);
    CHECK(report.loading == 0);

    // With room, nothing goes, as it may be needed again.
    CHECK(settle(*streamer, levels, {}, k_plenty) == levels);
}

TEST_CASE("mips asks for a few at a time, those in view and the blurriest first") {
    const auto streamer = make_streamer();
    for (TextureId id = 0; id < 8; ++id) {
        (void)streamer->add(square(), k_kept);
    }
    for (TextureId id = 0; id < 8; ++id) {
        streamer->need(id, id == 5 ? 1024.0f : 300.0f, id >= 4);
    }
    const auto first = streamer->update(0.1, k_plenty);
    REQUIRE(first.size() == 4);
    CHECK(first[0].id == 5);
    CHECK(first[0].from_level == 0);
    CHECK(first[1].id == 4);
    CHECK(first[3].id == 7);
    CHECK(streamer->report().loading == 4);
    // Nothing more until those have come, and with no time gone, the needs are still the last.
    CHECK(streamer->update(0.0, k_plenty).empty());
    streamer->arrived(5);
    const auto next = streamer->update(0.0, k_plenty);
    REQUIRE(next.size() == 1);
    CHECK(next[0].id == 0);
}

TEST_CASE("Without room, mips takes back what isn't needed, longest unneeded first") {
    const auto streamer = make_streamer();
    (void)streamer->add(square(), k_kept);
    (void)streamer->add(square(), k_kept);
    (void)streamer->add(square(), k_kept);
    const std::uint64_t budget = 2 * bytes_from(0) + bytes_from(k_kept);
    std::vector<std::uint32_t> levels =
        settle(*streamer, {k_kept, k_kept, k_kept}, {{1024.0f}}, budget);
    levels = settle(*streamer, levels, {{0.0f}, {1024.0f}}, budget);
    CHECK(levels == std::vector<std::uint32_t>{0, 0, k_kept});
    levels = settle(*streamer, levels, {{0.0f}, {0.0f}, {1024.0f}}, budget);
    CHECK(levels == std::vector<std::uint32_t>{k_kept, 0, 0});
    CHECK(streamer->report().levels_short == 0);
}

TEST_CASE("When what the view needs doesn't fit, all are blurrier together, and settle") {
    const auto streamer = make_streamer();
    std::vector<std::uint32_t> levels;
    std::vector<Need> needs;
    for (TextureId id = 0; id < 4; ++id) {
        (void)streamer->add(square(), k_kept);
        levels.push_back(k_kept);
        needs.push_back({1024.0f, id != 3});
    }
    // Three from level 1, and the one out of view from the next.
    const std::uint64_t budget = 3 * bytes_from(1) + bytes_from(2);
    levels = settle(*streamer, levels, needs, budget);
    CHECK(levels == std::vector<std::uint32_t>{1, 1, 1, 2});
    CHECK(streamer->report().levels_short == 1);
    // A smaller budget, as when another program needs memory, and then a larger one.
    for (int frame = 0; frame < 4; ++frame) {
        for (TextureId id = 0; id < 4; ++id) {
            streamer->need(id, 1024.0f, id != 3);
        }
        for (const Change change : streamer->update(0.1, 4 * bytes_from(3))) {
            CHECK(change.from_level > levels[change.id]);
            levels[change.id] = change.from_level;
            streamer->arrived(change.id);
        }
    }
    CHECK(streamer->report().bytes <= 4 * bytes_from(3));
    levels = settle(*streamer, levels, needs, k_plenty);
    CHECK(levels == std::vector<std::uint32_t>{0, 0, 0, 0});
}

TEST_CASE("mips doesn't ask again for a texture that couldn't be read, and reuses numbers") {
    const auto streamer = make_streamer();
    const TextureId id = streamer->add(square(), k_kept);
    streamer->need(id, 1024.0f, true);
    REQUIRE(streamer->update(0.1, k_plenty).size() == 1);
    streamer->failed(id);
    CHECK(streamer->report().bytes == bytes_from(k_kept));
    streamer->need(id, 1024.0f, true);
    CHECK(streamer->update(0.1, k_plenty).empty());
    streamer->remove(id);
    CHECK(streamer->report().textures == 0);
    // Answers and needs for one that is gone do nothing.
    streamer->arrived(id);
    streamer->need(id, 1024.0f, true);
    CHECK(streamer->update(0.1, k_plenty).empty());
    CHECK(streamer->add(square(), k_kept) == id);
    streamer->need(id, 1024.0f, true);
    CHECK(streamer->update(0.1, k_plenty).size() == 1);
}
