#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/level_streaming/level_streaming.h"

#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_level_streaming_areas(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::level_streaming;
using core::Vec3;

core::Result<core::CreatedModule<LevelStreaming>> create(const char* settings) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_level_streaming_areas(registry).has_value());
    const core::Config config = core::Config::parse(settings).value();
    const std::vector<std::string> preference{"areas"};
    return registry.create<LevelStreaming>(preference, config);
}

core::Aabb box(float from, float to) {
    return core::Aabb{Vec3{from, 0.0f, 0.0f}, Vec3{to, 3.0f, 3.0f}};
}

// Four rooms in a row along X, 10 m each. Each names only the next one's door.
std::vector<Area> row() {
    return {Area{"a", box(0.0f, 10.0f), {1}}, Area{"b", box(10.5f, 20.0f), {2}},
            Area{"c", box(20.5f, 30.0f), {3}}, Area{"d", box(30.5f, 40.0f), {}}};
}

struct Row {
    std::unique_ptr<LevelStreaming> streaming;
    std::array<AreaWish, 4> wishes{};

    explicit Row(const char* settings) {
        auto created = create(settings);
        REQUIRE(created.has_value());
        streaming = std::move(created.value().instance);
        streaming->set_areas(row());
    }

    // One letter for each area: L, K or U.
    std::string at(float x, float seconds = 0.1f) {
        streaming->update(Vec3{x, 1.0f, 1.0f}, seconds, wishes);
        std::string text;
        for (const AreaWish& wish : wishes) {
            text += wish.wish == Wish::Load ? 'L' : wish.wish == Wish::Keep ? 'K' : 'U';
        }
        return text;
    }
};

} // namespace

TEST_CASE("The area the viewer is in and its neighbors load, the nearest first") {
    Row row("");
    CHECK(row.at(5.0f) == "LLUU");
    CHECK(row.wishes[0].priority > row.wishes[1].priority);

    // A door goes both ways, though only one side names it.
    CHECK(row.at(19.0f) == "LLLU");
    CHECK(row.wishes[1].priority > row.wishes[2].priority);
    // Both are one door away, and the viewer is nearer to the third.
    CHECK(row.wishes[2].priority > row.wishes[0].priority);
}

TEST_CASE("The next level's neighbors load, even from an area with the same number") {
    Row levels("");
    CHECK(levels.at(5.0f) == "LLUU");
    levels.streaming->set_areas(row());
    CHECK(levels.at(5.0f) == "LLUU");
}

TEST_CASE("Between areas the last one still counts") {
    Row row("");
    CHECK(row.at(5.0f) == "LLUU");
    CHECK(row.at(10.2f) == "LLUU");
    CHECK(row.at(10.7f) == "LLLU");
}

TEST_CASE("An area stays for a while after it falls behind") {
    Row row("[level_streaming.areas]\nkeep_seconds = 2.0\n");
    CHECK(row.at(5.0f) == "LLUU");
    CHECK(row.at(25.0f, 1.0f) == "KLLL");
    CHECK(row.at(25.0f, 0.9f) == "KLLL");
    // Coming near again starts the time over.
    CHECK(row.at(15.0f, 0.5f) == "LLLK");
    CHECK(row.at(25.0f, 1.5f) == "KLLL");
    CHECK(row.at(25.0f, 1.0f) == "ULLL");
}

TEST_CASE("Settings load more doors ahead, or by distance") {
    Row two("[level_streaming.areas]\ndoors = 2\n");
    CHECK(two.at(5.0f) == "LLLU");

    Row nearby("[level_streaming.areas]\ndoors = 0\ndistance = 6.0\n");
    CHECK(nearby.at(5.0f) == "LLUU");
    CHECK(nearby.at(2.0f, 100.0f) == "LUUU");
}

TEST_CASE("Before the viewer has been in an area, nothing loads") {
    Row row("");
    CHECK(row.at(-50.0f) == "UUUU");
}

TEST_CASE("The smallest of overlapping areas is the one the viewer is in") {
    const std::vector<Area> areas{Area{"house", box(0.0f, 30.0f), {}},
                                  Area{"cellar", box(10.0f, 15.0f), {}}};
    CHECK(area_at(areas, Vec3{12.0f, 1.0f, 1.0f}) == 1u);
    CHECK(area_at(areas, Vec3{5.0f, 1.0f, 1.0f}) == 0u);
    CHECK_FALSE(area_at(areas, Vec3{5.0f, 9.0f, 1.0f}).has_value());
}

TEST_CASE("Settings out of range are refused") {
    for (const char* settings :
         {"doors = -1", "doors = \"x\"", "distance = -2.0", "keep_seconds = \"long\""}) {
        CAPTURE(settings);
        const auto created =
            create((std::string("[level_streaming.areas]\n") + settings + "\n").c_str());
        CHECK_FALSE(created.has_value());
    }
}
