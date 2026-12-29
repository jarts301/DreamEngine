#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "dream/visibility/visibility.h"

#include "dream/core/config.h"
#include "dream/core/math/matrix.h"
#include "dream/core/module_registry.h"

#include <doctest/doctest.h>

#include <memory>
#include <random>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_visibility_portals(core::ModuleRegistry& registry);
}

namespace {

using namespace dream;
using namespace dream::visibility;
using core::Aabb;
using core::Vec3;

std::unique_ptr<Visibility> create() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_visibility_portals(registry).has_value());
    const std::vector<std::string> preference{"portals"};
    auto created = registry.create<Visibility>(preference, core::Config::parse("").value());
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

View look(Vec3 eye, Vec3 target) {
    return View{core::perspective(core::radians(60.0f), 1.5f, 0.1f, 100.0f) *
                    core::look_at(eye, target, Vec3{0.0f, 1.0f, 0.0f}),
                eye};
}

// Rooms of 10 by 10 m and 3 m high, by their corner on the floor.
Aabb room(float x, float z) {
    return Aabb{Vec3{x, 0.0f, z}, Vec3{x + 10.0f, 3.0f, z + 10.0f}};
}

// Three rooms in a row along X, with doorways 2 m wide in the middle of their walls, and a fourth
// beside the third.
struct Row {
    std::unique_ptr<Visibility> module = create();
    std::vector<SeenPlace> seen = std::vector<SeenPlace>(4);

    Row() {
        module->set_places(
            {room(0.0f, 0.0f), room(10.0f, 0.0f), room(20.0f, 0.0f), room(20.0f, 10.0f)},
            {Opening{0, 1, {{10.0f, 0.0f, 4.0f}, {10.0f, 2.0f, 6.0f}}},
             Opening{1, 2, {{20.0f, 0.0f, 4.0f}, {20.0f, 2.0f, 6.0f}}},
             Opening{3, 2, {{24.0f, 0.0f, 10.0f}, {26.0f, 2.0f, 10.0f}}}});
    }
    std::string from(const View& view) {
        module->find(view, seen);
        std::string found;
        for (const SeenPlace& place : seen) {
            found += place.seen ? '1' : '0';
        }
        return found;
    }
};

} // namespace

TEST_CASE("Portals see through doorways that line up") {
    Row row;
    // Along the row: the third room, but not the one around its corner.
    CHECK(row.from(look({2.0f, 1.5f, 5.0f}, {10.0f, 1.5f, 5.0f})) == "1110");
    // The other way there is only a wall.
    CHECK(row.from(look({2.0f, 1.5f, 5.0f}, {0.0f, 1.5f, 5.0f})) == "1000");
    // At a slant the second doorway is out of sight.
    CHECK(row.from(look({8.0f, 1.5f, 1.0f}, {10.0f, 1.5f, 5.0f})) == "1100");
    // From the third room, both of the others.
    CHECK(row.from(look({29.0f, 1.5f, 1.0f}, {22.0f, 1.5f, 8.0f})) == "0111");
}

TEST_CASE("Portals see only a part of the next room") {
    Row row;
    REQUIRE(row.from(look({2.0f, 1.5f, 5.0f}, {10.0f, 1.5f, 5.0f})) == "1110");
    const auto shows = [&](std::size_t place, Vec3 at) {
        const Vec3 half{0.2f, 0.2f, 0.2f};
        return core::intersects(row.seen[place].through, Aabb{at - half, at + half});
    };
    CHECK(shows(1, {15.0f, 1.0f, 5.0f}));
    // In the camera's view, but behind the wall.
    CHECK(shows(0, {15.0f, 1.0f, 8.5f}));
    CHECK_FALSE(shows(1, {15.0f, 1.0f, 8.5f}));
}

TEST_CASE("Portals see nothing through a closed door") {
    Row row;
    const View view = look({2.0f, 1.5f, 5.0f}, {10.0f, 1.5f, 5.0f});
    row.module->set_open(0, false);
    CHECK(row.from(view) == "1000");
    row.module->set_open(0, true);
    row.module->set_open(1, false);
    CHECK(row.from(view) == "1100");
    // One that isn't there.
    row.module->set_open(9, false);
}

TEST_CASE("Portals see both rooms from a doorway, and all from outside") {
    Row row;
    // In the doorway, looking along the wall.
    CHECK(row.from(look({10.0f, 1.5f, 5.0f}, {10.0f, 1.5f, 9.0f})).starts_with("11"));
    CHECK(row.from(look({9.95f, 1.5f, 5.0f}, {20.0f, 1.5f, 5.0f})) == "1110");
    CHECK(row.from(look({-20.0f, 1.5f, 5.0f}, {-30.0f, 1.5f, 5.0f})) == "1111");
}

TEST_CASE("Portals see all of a place through an opening of unknown size") {
    const auto module = create();
    module->set_places({room(0.0f, 0.0f), room(10.0f, 0.0f)}, {Opening{0, 1, {}}});
    std::vector<SeenPlace> seen(2);
    module->find(look({5.0f, 1.5f, 5.0f}, {0.0f, 1.5f, 5.0f}), seen);
    CHECK(seen[1].seen);
}

TEST_CASE("Portals never leave out what can be seen") {
    // Nine rooms, three by three, with a doorway in every wall between two.
    std::vector<Aabb> places;
    std::vector<Opening> openings;
    for (std::uint32_t z = 0; z < 3; ++z) {
        for (std::uint32_t x = 0; x < 3; ++x) {
            const float left = static_cast<float>(x) * 10.0f;
            const float back = static_cast<float>(z) * 10.0f;
            places.push_back(room(left, back));
            const std::uint32_t here = z * 3 + x;
            if (x < 2) {
                openings.push_back(
                    {here,
                     here + 1,
                     {{left + 10.0f, 0.0f, back + 3.0f}, {left + 10.0f, 2.5f, back + 6.0f}}});
            }
            if (z < 2) {
                openings.push_back(
                    {here,
                     here + 3,
                     {{left + 5.0f, 0.0f, back + 10.0f}, {left + 8.0f, 2.5f, back + 10.0f}}});
            }
        }
    }
    const auto module = create();
    module->set_places(places, openings);

    std::mt19937 random(7);
    const auto between = [&](float low, float high) {
        return low + (high - low) * static_cast<float>(random()) / 4294967295.0f;
    };
    const auto inside = [&] {
        return Vec3{between(0.2f, 29.8f), between(0.2f, 2.8f), between(0.2f, 29.8f)};
    };
    const auto room_of = [](Vec3 at) {
        return static_cast<std::size_t>(at.z / 10.0f) * 3 + static_cast<std::size_t>(at.x / 10.0f);
    };
    // Whether the straight line between two points goes only through doorways.
    const auto clear = [&](Vec3 a, Vec3 b) {
        for (const float wall : {10.0f, 20.0f}) {
            if ((a.x < wall) != (b.x < wall)) {
                const Vec3 at = a + (b - a) * ((wall - a.x) / (b.x - a.x));
                const float z = at.z - std::floor(at.z / 10.0f) * 10.0f;
                if (at.y > 2.5f || z < 3.0f || z > 6.0f) {
                    return false;
                }
            }
            if ((a.z < wall) != (b.z < wall)) {
                const Vec3 at = a + (b - a) * ((wall - a.z) / (b.z - a.z));
                const float x = at.x - std::floor(at.x / 10.0f) * 10.0f;
                if (at.y > 2.5f || x < 5.0f || x > 8.0f) {
                    return false;
                }
            }
        }
        return true;
    };

    std::vector<SeenPlace> seen(places.size());
    int far_ones = 0;
    int hidden = 0;
    int wrong = 0;
    for (int turn = 0; turn < 2000; ++turn) {
        const Vec3 eye = inside();
        const View view = look(eye, inside());
        module->find(view, seen);
        const core::Frustum camera = core::frustum_from(view.view_projection);
        for (int point = 0; point < 50; ++point) {
            const Vec3 at = inside();
            const Vec3 half{0.01f, 0.01f, 0.01f};
            const Aabb box{at - half, at + half};
            const SeenPlace& place = seen[room_of(at)];
            const bool shown = place.seen && core::intersects(place.through, box);
            if (!core::intersects(camera, Aabb{at, at}) || !clear(eye, at)) {
                hidden += shown ? 0 : 1;
                continue;
            }
            far_ones += room_of(at) != room_of(eye) ? 1 : 0;
            wrong += shown ? 0 : 1;
        }
    }
    CHECK(wrong == 0);
    // The test saw enough of both.
    CHECK(far_ones > 500);
    CHECK(hidden > 10000);
}
