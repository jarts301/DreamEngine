#include "dream/runtime/streamed_textures.h"

#include "dream/runtime/model.h"
#include "dream/runtime/virtual_file_system.h"
#include "fake_device.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using texture_streaming::Change;

namespace {

// Reads files that are a 64x64 texture's levels, the smallest first, as Rgba8.
class PlainLevels final : public texture_decoder::TextureDecoder {
public:
    static rhi::TextureDesc desc_from(std::uint32_t level) {
        return {.width = 64u >> level,
                .height = 64u >> level,
                .format = rhi::TextureFormat::Rgba8Srgb,
                .mip_levels = 7 - level,
                .generate_mipmaps = false};
    }
    static std::size_t bytes_from(std::uint32_t level) {
        return rhi::texture_bytes(desc_from(level));
    }

    core::Result<texture_decoder::Decoded> decode(std::span<const std::byte> file,
                                                  const rhi::Device& device) override {
        return decode_from(file, device, 0);
    }
    core::Result<texture_decoder::Levels> levels(std::span<const std::byte>,
                                                 const rhi::Device&) override {
        texture_decoder::Levels levels{.desc = desc_from(0), .file_bytes = {}};
        for (std::uint32_t level = 0; level < 7; ++level) {
            levels.file_bytes.push_back(bytes_from(level));
        }
        return levels;
    }
    core::Result<texture_decoder::Decoded>
    decode_from(std::span<const std::byte> file, const rhi::Device&, std::uint32_t level) override {
        if (file.size() < bytes_from(level)) {
            return core::Error{core::ErrorCode::ParseError, "too short"};
        }
        return texture_decoder::Decoded{.desc = desc_from(level),
                                        .pixels = std::vector<std::byte>(bytes_from(level))};
    }
    rhi::TextureFormat color_format(const rhi::Device&) const override {
        return rhi::TextureFormat::Rgba8Srgb;
    }
};

struct Script {
    // What each update asks for, in order, and nothing once they are over.
    std::vector<std::vector<Change>> changes;
    std::size_t updates = 0;
    std::vector<std::uint64_t> budgets;
    struct Need {
        texture_streaming::TextureId id = 0;
        float texels = 0.0f;
        bool in_view = false;
        bool operator==(const Need&) const = default;
    };
    std::vector<Need> needs;
    std::vector<texture_streaming::TextureId> arrived;
    std::vector<texture_streaming::TextureId> failed;
    std::vector<texture_streaming::TextureId> removed;
    std::uint32_t added = 0;
};

class Scripted final : public texture_streaming::TextureStreamer {
public:
    explicit Scripted(Script& script) : m_script(script) {}
    bool streams() const noexcept override {
        return true;
    }
    texture_streaming::TextureId add(const rhi::TextureDesc&, std::uint32_t) override {
        // Not the runtime's own number.
        return 10 + m_script.added++;
    }
    void remove(texture_streaming::TextureId id) override {
        m_script.removed.push_back(id);
    }
    void need(texture_streaming::TextureId id, float texels, bool in_view) override {
        m_script.needs.push_back({id, texels, in_view});
    }
    std::span<const Change> update(double, std::uint64_t budget) override {
        m_script.budgets.push_back(budget);
        const std::size_t now = m_script.updates++;
        return now < m_script.changes.size() ? std::span<const Change>(m_script.changes[now])
                                             : std::span<const Change>{};
    }
    void arrived(texture_streaming::TextureId id) override {
        m_script.arrived.push_back(id);
    }
    void failed(texture_streaming::TextureId id) override {
        m_script.failed.push_back(id);
    }
    texture_streaming::Report report() const override {
        return {};
    }

private:
    Script& m_script;
};

struct Fixture {
    FakeState state;
    FakePlatform platform{state};
    VirtualFileSystem files{platform};
    FakeDeviceState device_state;
    FakeDevice device{device_state};
    PlainLevels decoder;
    Script script;

    Fixture() {
        // Inside a larger file, as a texture in a model is.
        state.assets["models/wall.glb"] = std::vector<std::byte>(100 + PlainLevels::bytes_from(0));
    }

    std::unique_ptr<StreamedTextures> make(TextureStreamingOptions options) {
        return std::make_unique<StreamedTextures>(
            device, decoder, files, std::make_unique<Scripted>(script), std::move(options));
    }

    StreamedImage image() {
        StreamedImage image{.whole = PlainLevels::desc_from(0),
                            .kept_level = 2,
                            .file_bytes = decoder.levels({}, device).value().file_bytes,
                            .path = "assets:/models/wall.glb",
                            .offset = 100};
        // Read as data, as a normal map is.
        image.whole.format = rhi::TextureFormat::Rgba8Unorm;
        return image;
    }
};

constexpr StreamedMaterial only_color(std::uint32_t number) {
    return {number, k_not_streamed, k_not_streamed, k_not_streamed, k_not_streamed};
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "Sharper textures take the small ones' place as they come (ADR 0195)") {
    const auto streamed = make({.budget_bytes = 1000, .sharpness = 2.0f, .wait = true});
    const rhi::TextureHandle small{.index = 77, .generation = 1};
    renderer::MeshMaterial material{.base_color_texture = small, .normal_texture = small};
    {
        const StreamedTextures::Ticket ticket = streamed->add(image());
        CHECK(streamed->gave(ticket));
        streamed->need(only_color(ticket.number()), 30.0f, true);
        CHECK(script.needs == std::vector<Script::Need>{{10, 60.0f, true}});
        streamed->use(only_color(ticket.number()), material);
        CHECK(material.base_color_texture == small);

        script.changes = {{{.id = 10, .from_level = 1}}, {{.id = 10, .from_level = 0}}};
        streamed->update(0.1);
        // Both, as it waits until nothing more is asked for.
        CHECK(script.updates == 3);
        CHECK(script.budgets.front() == 1000);
        CHECK(script.arrived == std::vector<texture_streaming::TextureId>{10, 10});
        REQUIRE(device_state.textures.size() == 2);
        CHECK(device_state.textures[0].width == 32);
        CHECK(device_state.textures[0].mip_levels == 6);
        CHECK(device_state.textures[1].width == 64);
        CHECK(device_state.textures[1].format == rhi::TextureFormat::Rgba8Unorm);
        streamed->use(only_color(ticket.number()), material);
        CHECK(material.base_color_texture == rhi::TextureHandle{.index = 2, .generation = 1});
        CHECK(material.normal_texture == small);

        // Back to the small one, which needs no reading.
        script.changes.resize(4);
        script.changes[3] = {{.id = 10, .from_level = 2}};
        streamed->update(0.1);
        CHECK(device_state.textures.size() == 2);
        CHECK(script.arrived.size() == 3);
        material.base_color_texture = small;
        streamed->use(only_color(ticket.number()), material);
        CHECK(material.base_color_texture == small);
    }
    CHECK(script.removed == std::vector<texture_streaming::TextureId>{10});
}

TEST_CASE_FIXTURE(Fixture, "A texture that can't be read again stays as it is") {
    const auto streamed = make({.budget_bytes = 1000, .wait = true});
    const StreamedTextures::Ticket ticket = streamed->add(image());
    SUBCASE("as its file is gone") {
        state.assets.clear();
    }
    SUBCASE("as its file is another now") {
        state.assets["models/wall.glb"].resize(200);
    }
    script.changes = {{{.id = 10, .from_level = 0}}};
    streamed->update(0.1);
    CHECK(script.failed == std::vector<texture_streaming::TextureId>{10});
    CHECK(script.arrived.empty());
    CHECK(device_state.textures.empty());
}

TEST_CASE_FIXTURE(Fixture, "Without waiting, textures come frames later, one a frame") {
    const auto streamed = make({.budget_bytes = 1000});
    std::optional<StreamedTextures::Ticket> gone(streamed->add(image()));
    const StreamedTextures::Ticket first = streamed->add(image());
    const StreamedTextures::Ticket second = streamed->add(image());
    script.changes = {
        {{.id = 10, .from_level = 0}, {.id = 11, .from_level = 0}, {.id = 12, .from_level = 1}}};
    streamed->update(0.1);
    CHECK(device_state.textures.empty());
    // One whose model is gone by the time it comes, and whose number another has taken.
    gone.reset();
    const StreamedTextures::Ticket other = streamed->add(image());
    for (int tries = 0; tries < 5000 && script.arrived.size() < 2; ++tries) {
        const std::size_t before = device_state.textures.size();
        streamed->update(0.1);
        CHECK(device_state.textures.size() <= before + 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(script.arrived == std::vector<texture_streaming::TextureId>{11, 12});
    CHECK(device_state.textures.size() == 2);
}

TEST_CASE_FIXTURE(Fixture, "Tickets outlive what gave them, and it stops with work left") {
    auto streamed = make({.budget_bytes = 1000});
    std::optional<StreamedTextures::Ticket> ticket(streamed->add(image()));
    script.changes = {{{.id = 10, .from_level = 0}}};
    streamed->update(0.1);
    streamed.reset();
    streamed = make({.budget_bytes = 1000});
    CHECK_FALSE(streamed->gave(*ticket));
    ticket.reset();
    CHECK(script.removed.empty());
}

TEST_CASE_FIXTURE(Fixture, "The budget comes from the card's memory, and leaves room for others") {
    constexpr std::uint64_t k_megabyte = 1024 * 1024;
    const auto streamed = make({});
    streamed->update(0.1);
    // A device that doesn't say.
    CHECK(streamed->budget_bytes() == 512 * k_megabyte);
    device_state.memory =
        rhi::MemoryUsage{.used_bytes = 700 * k_megabyte, .budget_bytes = 1000 * k_megabyte};
    streamed->update(0.1);
    CHECK(streamed->budget_bytes() == 512 * k_megabyte);
    // Looked at twice a second.
    streamed->update(0.5);
    CHECK(streamed->budget_bytes() == 200 * k_megabyte);
    device_state.memory->used_bytes = 5000 * k_megabyte;
    streamed->update(0.5);
    CHECK(streamed->budget_bytes() == 64 * k_megabyte);
}

TEST_CASE("The version of a texture that stays is whole blocks, and not smaller than asked") {
    const auto kept = [](std::uint32_t width, std::uint32_t height, std::uint32_t levels,
                         std::uint32_t smallest) {
        return kept_level_of({.width = width, .height = height, .mip_levels = levels}, smallest);
    };
    CHECK(kept(2048, 2048, 12, 256) == 3);
    CHECK(kept(2048, 1024, 12, 256) == 3);
    CHECK(kept(2048, 2048, 2, 256) == 1);
    CHECK(kept(256, 256, 9, 256) == 0);
    CHECK(kept(2048, 2048, 1, 256) == 0);
    // 1000, 500 and then 250, which isn't whole blocks.
    CHECK(kept(1000, 1000, 10, 16) == 1);
    CHECK(kept(1022, 1022, 10, 16) == 0);
    CHECK(kept(2048, 16, 12, 16) == 2);
}

TEST_CASE("The settings of texture streaming are read, and mistakes in them told") {
    const auto read = [](const std::string& text) {
        return read_texture_streaming_options(core::Config::parse(text).value());
    };
    const TextureStreamingOptions plain = read("").value();
    CHECK(plain.budget_bytes == 0);
    CHECK(plain.smallest == 256);
    CHECK_FALSE(plain.wait);
    const TextureStreamingOptions set =
        read("[texture_streaming]\nbudget_mb = 1.5\nsmallest = 64\nsharpness = 0.5\n"
             "keep_whole = [\"assets:/models/hero.glb\", \"models/hand.glb\"]\nwait = true\n")
            .value();
    CHECK(set.budget_bytes == 3 * 512 * 1024);
    CHECK(set.smallest == 64);
    CHECK(set.sharpness == 0.5f);
    CHECK(set.keep_whole == std::vector<std::string>{"models/hero.glb", "models/hand.glb"});
    CHECK(set.wait);
    for (const char* wrong :
         {"budget_mb = -1", "smallest = 8", "sharpness = 0", "keep_whole = 3", "wait = 1"}) {
        CAPTURE(wrong);
        CHECK_FALSE(read(std::string("[texture_streaming]\n") + wrong).has_value());
    }
}

TEST_CASE_FIXTURE(Fixture, "A model's large cooked images are decoded only in part") {
    ModelData data;
    data.vertices = {{.position = {0, 0, 0}, .normal = {0, 0, 1}, .uv = {0, 0}},
                     {.position = {2, 0, 0}, .normal = {0, 0, 1}, .uv = {1, 0}},
                     {.position = {0, 2, 0}, .normal = {0, 0, 1}, .uv = {0, 1}}};
    data.indices = {0, 1, 2, 0, 0, 0};
    data.materials.push_back(ModelMaterialData{.image = 0});
    data.parts.push_back(ModelPart{.first_index = 0, .index_count = 3, .bounds = {}});
    data.parts.push_back(ModelPart{.first_index = 3, .index_count = 3, .bounds = {}});
    ImageData cooked;
    cooked.ktx2.resize(PlainLevels::bytes_from(0));
    cooked.color = false;
    cooked.file = "assets:/models/wall.glb";
    cooked.offset = 100;
    data.images.push_back(cooked);
    // One that isn't known where it is.
    cooked.file.clear();
    data.images.push_back(cooked);

    const core::Result<PreparedModel> prepared = prepare_model(device, data, &decoder, 16);
    REQUIRE(prepared.has_value());
    REQUIRE(prepared.value().streamed.size() == 2);
    CHECK_FALSE(prepared.value().streamed[1].has_value());
    CHECK(prepared.value().images[1].desc.width == 64);
    REQUIRE(prepared.value().streamed[0].has_value());
    const StreamedImage& streamed = *prepared.value().streamed[0];
    CHECK(streamed.kept_level == 2);
    CHECK(streamed.offset == 100);
    CHECK(streamed.whole.width == 64);
    CHECK(streamed.whole.format == rhi::TextureFormat::Rgba8Unorm);
    CHECK(prepared.value().images[0].desc.width == 16);
    // Two meters of it show the texture once.
    CHECK(prepared.value().parts[0].uv_per_meter == doctest::Approx(0.5f));
    CHECK(prepared.value().parts[1].uv_per_meter == 0.0f);

    // Whole without streaming.
    const core::Result<PreparedModel> whole = prepare_model(device, data, &decoder);
    REQUIRE(whole.has_value());
    CHECK(whole.value().streamed.empty());
    CHECK(whole.value().images[0].desc.width == 64);
}
