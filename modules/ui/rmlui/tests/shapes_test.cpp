#include "shapes.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>

using namespace dream;
using namespace dream::modules;

namespace {

Shape box(float left, float top, float right, float bottom, std::uint32_t color = 0xff000000u) {
    return Shape{.vertices = {{.position = {left, top}, .uv = {}, .color = color},
                              {.position = {right, top}, .uv = {}, .color = color},
                              {.position = {right, bottom}, .uv = {}, .color = color},
                              {.position = {left, bottom}, .uv = {}, .color = color}},
                 .indices = {0, 1, 2, 0, 2, 3}};
}

float area(const Shape& shape) {
    float sum = 0.0f;
    for (std::size_t index = 0; index + 2 < shape.indices.size(); index += 3) {
        const core::Vec2 a = shape.vertices[shape.indices[index]].position;
        const core::Vec2 b = shape.vertices[shape.indices[index + 1]].position;
        const core::Vec2 c = shape.vertices[shape.indices[index + 2]].position;
        sum += std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) * 0.5f;
    }
    return sum;
}

} // namespace

TEST_CASE("An outline goes around a shape's outermost points") {
    Shape shape = box(0, 0, 10, 20);
    shape.vertices.push_back({.position = {5, 5}, .uv = {}});
    shape.vertices.push_back({.position = {5, 0}, .uv = {}});
    CHECK(outline_of(shape.vertices).size() == 4);
    CHECK(outline_of({}).empty());
    // Three points in a line have no area.
    shape.vertices.assign({{.position = {0, 0}}, {.position = {1, 1}}, {.position = {2, 2}}});
    CHECK(outline_of(shape.vertices).empty());
}

TEST_CASE("What is outside an outline covers the rest of a shape once") {
    const Shape shape = box(0, 0, 100, 100);
    // Inside it, across its corner, apart from it, and all around it.
    CHECK(area(outside_of(shape, outline_of(box(20, 30, 60, 50).vertices))) ==
          doctest::Approx(10000.0f - 800.0f));
    CHECK(area(outside_of(shape, outline_of(box(80, 90, 200, 200).vertices))) ==
          doctest::Approx(10000.0f - 200.0f));
    CHECK(area(outside_of(shape, outline_of(box(200, 0, 300, 100).vertices))) ==
          doctest::Approx(10000.0f));
    CHECK(area(outside_of(shape, outline_of(box(-10, -10, 110, 110).vertices))) ==
          doctest::Approx(0.0f));
    CHECK(area(outside_of(shape, {})) == doctest::Approx(10000.0f));
}

TEST_CASE("A softened box fades from all of its color inside to none outside") {
    const Shape soft = softened_box(box(100, 100, 300, 200, 0x80000000u), 10.0f);
    bool full = false;
    for (const ui::Vertex& vertex : soft.vertices) {
        const std::uint32_t alpha = vertex.color >> 24;
        CHECK(vertex.position.x >= 89.9f);
        CHECK(vertex.position.x <= 310.1f);
        CHECK(vertex.position.y >= 89.9f);
        CHECK(vertex.position.y <= 210.1f);
        CHECK(alpha <= 0x80u);
        full = full || alpha == 0x80u;
        if (vertex.position.x < 90.1f) {
            CHECK(alpha == 0);
        }
    }
    CHECK(full);
    // The rings don't cross, so nothing is covered twice: the box grown by 10, less its corners.
    CHECK(area(soft) == doctest::Approx(220.0f * 120.0f - (4.0f - 3.1416f) * 100.0f).epsilon(0.01));

    // Narrower than its fade, it still stays in one piece.
    const Shape thin = softened_box(box(0, 0, 100, 4), 10.0f);
    CHECK(area(thin) == doctest::Approx(120.0f * 24.0f - (4.0f - 3.1416f) * 100.0f).epsilon(0.02));
    CHECK(softened_box(box(0, 0, 10, 10), 0.0f).vertices.size() == 4);
}
