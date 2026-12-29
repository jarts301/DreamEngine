#include "dream/runtime/sight.h"

#include "dream/core/math/matrix.h"

#include <doctest/doctest.h>

#include <memory>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using core::Aabb;
using core::Vec3;

namespace {

// Sees the first place only, all of what the camera does.
class FirstOnly final : public visibility::Visibility {
public:
    void set_places(std::vector<Aabb>, std::vector<visibility::Opening>) override {}
    void set_open(std::uint32_t, bool) override {}
    void find(const visibility::View& view, std::span<visibility::SeenPlace> seen) override {
        for (std::size_t place = 0; place < seen.size(); ++place) {
            seen[place] = {place == 0, core::frustum_from(view.view_projection)};
        }
    }
};

Aabb around(Vec3 at) {
    const Vec3 half{0.5f, 0.5f, 0.5f};
    return Aabb{at - half, at + half};
}

const visibility::View k_view{
    core::perspective(1.0f, 1.0f, 0.1f, 100.0f) *
        core::look_at({5.0f, 1.0f, 9.0f}, {5.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}),
    {5.0f, 1.0f, 9.0f}};
const std::vector<Aabb> k_places{{{0.0f, 0.0f, 0.0f}, {10.0f, 3.0f, 10.0f}},
                                 {{0.0f, 0.0f, -10.0f}, {10.0f, 3.0f, 0.0f}}};

} // namespace

TEST_CASE("Sight leaves out what is only in places out of sight") {
    Sight sight;
    REQUIRE(sight.initialize(std::make_unique<FirstOnly>()).has_value());
    sight.set_places(k_places, {visibility::Opening{0, 1, {}}});
    // Before the first look, all of it is.
    CHECK(sight.sees(around({5.0f, 1.0f, -5.0f})));
    sight.look(k_view);
    CHECK(sight.sees_place(0));
    CHECK_FALSE(sight.sees_place(1));
    CHECK(sight.sees(around({5.0f, 1.0f, 5.0f})));
    CHECK_FALSE(sight.sees(around({5.0f, 1.0f, -5.0f})));
    // In the wall between both, in no place, and of no known size.
    CHECK(sight.sees(around({5.0f, 1.0f, 0.2f})));
    CHECK(sight.sees(around({5.0f, 1.0f, -50.0f})));
    CHECK(sight.sees(Aabb{}));
    // In the first place, but behind the camera.
    CHECK_FALSE(sight.sees(Aabb{{4.5f, 0.5f, 9.5f}, {5.5f, 1.5f, 9.9f}}));
}

TEST_CASE("Sight sees everything without openings or a module") {
    Sight sight;
    sight.set_places(k_places, {});
    sight.look(k_view);
    CHECK(sight.sees(around({5.0f, 1.0f, -5.0f})));
    REQUIRE(sight.initialize(std::make_unique<FirstOnly>()).has_value());
    sight.set_places(k_places, {});
    sight.look(k_view);
    CHECK(sight.sees(around({5.0f, 1.0f, -5.0f})));
    CHECK(sight.sees_place(1));
    CHECK_FALSE(sight.initialize(nullptr).has_value());
}
