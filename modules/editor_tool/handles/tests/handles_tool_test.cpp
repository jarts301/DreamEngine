#include "dream/core/module_registry.h"
#include "dream/editor_tool/editor_tool.h"
#include "fake_editor.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_editor_tool_handles(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::editor_tool;
using core::Quat;
using core::Vec3;
using doctest::Approx;
using dream::editor_panel::tests::FakeUi;

namespace {

core::Result<std::unique_ptr<EditorTool>> make_tool(std::string_view config = "") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_editor_tool_handles(registry).has_value());
    const std::vector<std::string> names{"handles"};
    auto created = registry.create<EditorTool>(names, core::Config::parse(config).value());
    if (!created.has_value()) {
        return created.error();
    }
    return std::move(created.value().instance);
}

// Entities one meter wide, over a floor at height 0 that may slope.
class FakeToolScene final : public ToolScene {
public:
    std::vector<Item> items;
    std::optional<Vec3> floor;
    int steps = 0;
    bool in_step = false;
    int lines = 0;

    std::vector<Item> selected() const override {
        return items;
    }
    void place(std::span<const Item> placed) override {
        items.assign(placed.begin(), placed.end());
    }
    void begin_step() override {
        CHECK_FALSE(in_step);
        in_step = true;
        ++steps;
    }
    void end_step() override {
        CHECK(in_step);
        in_step = false;
    }
    core::Aabb bounds() const override {
        core::Aabb box;
        for (const Item& item : items) {
            const Vec3 at = core::transform_point(item.parent, item.position);
            box.add(at - Vec3{0.5f, 0.5f, 0.5f});
            box.add(at + Vec3{0.5f, 0.5f, 0.5f});
        }
        return box;
    }
    std::optional<Surface> surface(Vec3 origin, Vec3 direction) const override {
        if (!floor.has_value()) {
            return std::nullopt;
        }
        const float distance = -core::dot(origin, *floor) / core::dot(direction, *floor);
        return distance > 0.0f ? std::optional(Surface{origin + direction * distance, *floor})
                               : std::nullopt;
    }
    void line(Vec3, Vec3, core::Vec4) override {
        ++lines;
    }
};

Item at(Vec3 position, std::string name = "box") {
    Item item;
    item.name = std::move(name);
    item.position = position;
    return item;
}

// A person at `eye` who points at places in the world.
struct Hand {
    EditorTool& tool;
    FakeToolScene& scene;
    Vec3 eye{0.0f, 3.0f, 10.0f};
    bool flip = false;

    bool point(Vec3 target, bool pressed = false, bool held = false) {
        return tool.update(Frame{.eye = eye,
                                 .direction = core::normalized(target - eye),
                                 .pixel = 0.001f,
                                 .pressed = pressed,
                                 .held = held,
                                 .flip_snap = flip},
                           scene);
    }
    void drag(Vec3 from, Vec3 to) {
        CHECK(point(from));
        CHECK(point(from, true, true));
        point((from + to) * 0.5f, false, true);
        point(to, false, true);
        point(to);
        CHECK_FALSE(scene.in_step);
    }
};

// How long the handles are, seen from `eye`.
float size_at(Vec3 eye, Vec3 center) {
    return core::length(center - eye) * 0.11f;
}

void check(Vec3 value, Vec3 expected) {
    CHECK(value.x == Approx(expected.x).epsilon(0.002));
    CHECK(value.y == Approx(expected.y).epsilon(0.002));
    CHECK(value.z == Approx(expected.z).epsilon(0.002));
}

} // namespace

TEST_CASE("An arrow moves along its axis alone, as one step") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    scene.items = {at({1.0f, 1.0f, 0.0f})};
    Hand hand{*tool, scene};
    const float size = size_at(hand.eye, scene.items[0].position);
    const Vec3 grip = scene.items[0].position + Vec3{size * 0.7f, 0.0f, 0.0f};
    hand.drag(grip, grip + Vec3{2.13f, 0.0f, 0.0f});
    check(scene.items[0].position, {3.13f, 1.0f, 0.0f});
    CHECK(scene.steps == 1);
    CHECK(scene.lines > 0);

    // Away from the handles, a click is for selecting.
    CHECK_FALSE(hand.point({-5.0f, 0.0f, 0.0f}, true, true));
    CHECK(scene.steps == 1);
    scene.items.clear();
    CHECK_FALSE(hand.point({0.0f, 0.0f, 0.0f}));
}

TEST_CASE("Snapping moves to round places, and holding a key turns it around") {
    const auto tool = make_tool("[editor_tool.handles]\nmove = 0.5\n").value();
    FakeToolScene scene;
    scene.items = {at({1.1f, 1.0f, 0.0f})};
    Hand hand{*tool, scene};
    REQUIRE(tool->command("snap", scene));
    const float size = size_at(hand.eye, scene.items[0].position);
    const Vec3 grip = scene.items[0].position + Vec3{size * 0.7f, 0.0f, 0.0f};
    hand.drag(grip, grip + Vec3{1.6f, 0.0f, 0.0f});
    CHECK(scene.items[0].position.x == Approx(2.5f));

    hand.flip = true;
    const Vec3 again = scene.items[0].position + Vec3{size * 0.7f, 0.0f, 0.0f};
    hand.drag(again, again + Vec3{0.33f, 0.0f, 0.0f});
    CHECK(scene.items[0].position.x == Approx(2.83f).epsilon(0.002));
}

TEST_CASE("A square moves along two axes") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    scene.items = {at({0.0f, 0.0f, 0.0f})};
    Hand hand{*tool, scene, {4.0f, 6.0f, 8.0f}};
    const float size = size_at(hand.eye, {});
    // Between X and Z.
    const Vec3 grip{size * 0.4f, 0.0f, size * 0.4f};
    hand.drag(grip, grip + Vec3{1.0f, 0.0f, -2.0f});
    check(scene.items[0].position, {1.0f, 0.0f, -2.0f});
}

TEST_CASE("The middle puts things on what is under the pointer") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    scene.items = {at({0.0f, 4.0f, 0.0f})};
    Hand hand{*tool, scene};
    // With nothing there, at the same height.
    hand.eye = {0.0f, 9.0f, 6.0f};
    hand.drag(scene.items[0].position, {2.0f, 4.0f, 1.0f});
    check(scene.items[0].position, {2.0f, 4.0f, 1.0f});

    scene.floor = Vec3{0.0f, 1.0f, 0.0f};
    hand.drag(scene.items[0].position, {3.0f, 0.0f, -2.0f});
    check(scene.items[0].position, {3.0f, 0.5f, -2.0f});

    // To round places across the floor, still standing on it.
    REQUIRE(tool->command("snap", scene));
    hand.drag(scene.items[0].position, {1.1f, 0.0f, -1.2f});
    check(scene.items[0].position, {1.0f, 0.5f, -1.25f});
}

TEST_CASE("Drop puts things down on what is below them") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    CHECK_FALSE(tool->command("drop", scene));
    scene.items = {at({0.0f, 4.0f, 0.0f}, "a"), at({1.0f, 5.0f, 0.0f}, "b")};
    CHECK_FALSE(tool->command("drop", scene));
    scene.floor = Vec3{0.0f, 1.0f, 0.0f};
    CHECK(tool->command("drop", scene));
    check(scene.items[0].position, {0.0f, 0.5f, 0.0f});
    check(scene.items[1].position, {1.0f, 1.5f, 0.0f});
    CHECK(scene.steps == 1);
}

TEST_CASE("Things inside a turned and scaled parent still follow the pointer") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    scene.items = {at({1.0f, 0.0f, 0.0f})};
    scene.items[0].parent =
        core::transform({0.0f, 1.0f, 0.0f}, core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.2f),
                        {2.0f, 2.0f, 2.0f});
    Hand hand{*tool, scene};
    const Vec3 start = core::transform_point(scene.items[0].parent, scene.items[0].position);
    const Vec3 grip = start + Vec3{0.0f, size_at(hand.eye, start) * 0.7f, 0.0f};
    hand.drag(grip, grip + Vec3{0.0f, 1.5f, 0.0f});
    check(core::transform_point(scene.items[0].parent, scene.items[0].position),
          start + Vec3{0.0f, 1.5f, 0.0f});
}

TEST_CASE("A ring turns all of the selected around the main one") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    scene.items = {at({2.0f, 0.0f, 0.0f}, "a"), at({0.0f, 0.0f, 0.0f}, "main")};
    REQUIRE(tool->command("turn", scene));
    REQUIRE(tool->command("snap", scene));
    // From above, where the ring around Y is a circle.
    Hand hand{*tool, scene, {0.0f, 10.0f, 0.5f}};
    const float size = size_at(hand.eye, {});
    // A quarter turn, from X toward -Z, and a little more, which snapping takes off. Not from
    // where two rings cross.
    const auto on_ring = [&](float degrees) {
        const float angle = core::radians(degrees);
        return Vec3{std::cos(angle), 0.0f, -std::sin(angle)} * size;
    };
    hand.drag(on_ring(30.0f), on_ring(123.0f));
    check(scene.items[0].position, {0.0f, 0.0f, -2.0f});
    check(scene.items[1].position, {0.0f, 0.0f, 0.0f});
    for (const Item& item : scene.items) {
        check(core::rotate(item.rotation, {1.0f, 0.0f, 0.0f}), {0.0f, 0.0f, -1.0f});
    }

    // Seen from its side, dragging along it turns too.
    Hand side{*tool, scene, {0.0f, 0.0f, 10.0f}};
    const float seen = size_at(side.eye, {});
    side.drag(Vec3{0.5f, 0.0f, 0.866f} * seen, Vec3{1.5f, 0.0f, 0.866f} * seen);
    const Vec3 forward = core::rotate(scene.items[1].rotation, {1.0f, 0.0f, 0.0f});
    CHECK(forward.y == Approx(0.0f).epsilon(0.001));
    CHECK(forward.x < -0.3f);
}

TEST_CASE("Scaling stretches one axis, or all three") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    scene.items = {at({0.0f, 0.0f, 0.0f})};
    scene.items[0].scale = {2.0f, 1.0f, 1.0f};
    REQUIRE(tool->command("scale", scene));
    Hand hand{*tool, scene};
    const float size = size_at(hand.eye, {});
    hand.drag({size * 0.6f, 0.0f, 0.0f}, {size * 0.9f, 0.0f, 0.0f});
    check(scene.items[0].scale, {3.0f, 1.0f, 1.0f});

    REQUIRE(tool->command("snap", scene));
    hand.drag({0.0f, 0.0f, 0.0f}, {size * 0.52f, 0.0f, 0.0f});
    check(scene.items[0].scale, {4.5f, 1.5f, 1.5f});
    // Never to nothing, or inside out.
    hand.drag({0.0f, 0.0f, 0.0f}, {-20.0f, 0.0f, 0.0f});
    CHECK(scene.items[0].scale.x > 0.0f);
}

TEST_CASE("Cancel puts everything back") {
    const auto tool = make_tool().value();
    FakeToolScene scene;
    scene.items = {at({0.0f, 0.0f, 0.0f})};
    CHECK_FALSE(tool->command("cancel", scene));
    Hand hand{*tool, scene};
    const float size = size_at(hand.eye, {});
    CHECK(hand.point({size * 0.7f, 0.0f, 0.0f}, true, true));
    hand.point({size * 2.0f, 0.0f, 0.0f}, false, true);
    CHECK(scene.items[0].position.x > 0.5f);
    // Not while dragging.
    CHECK_FALSE(tool->command("turn", scene));
    CHECK(tool->command("cancel", scene));
    CHECK(scene.items[0].position.x == Approx(0.0f));
    CHECK_FALSE(scene.in_step);
    hand.point({size * 3.0f, 0.0f, 0.0f}, false, true);
    CHECK(scene.items[0].position.x == Approx(0.0f));
}

TEST_CASE("The handles' buttons choose what they do, and their settings are checked") {
    const auto tool = make_tool("[editor_tool.handles]\nmove = 0.3\n").value();
    FakeToolScene scene;
    FakeUi ui;
    ui.clicks.insert("0.3 m##tool.step");
    tool->draw_options(ui);
    CHECK(ui.showed("[Move]##tool.Move"));
    FakeUi next;
    next.clicks.insert("Turn##tool.Turn");
    tool->draw_options(next);
    CHECK(next.showed("Move##tool.Move") == false);
    CHECK(next.showed("15 deg##tool.step"));
    REQUIRE(tool->command("move", scene));
    FakeUi last;
    tool->draw_options(last);
    CHECK(last.showed("0.5 m##tool.step"));
    CHECK_FALSE(tool->command("sing", scene));

    for (const char* wrong : {"move = 0", "turn = \"far\"", "scale = -1"}) {
        CAPTURE(wrong);
        CHECK_FALSE(make_tool(std::string("[editor_tool.handles]\n") + wrong).has_value());
    }
}
