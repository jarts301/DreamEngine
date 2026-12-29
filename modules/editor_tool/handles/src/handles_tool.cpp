// Handles on the selected entities: arrows to move them, rings to turn them and bars to scale them,
// each with a snap to round numbers. The middle of the move handle puts them on what is under the
// pointer.

#include "dream/core/module_registry.h"
#include "dream/editor_tool/editor_tool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace editor_tool;
using core::Mat4;
using core::Quat;
using core::Vec3;
using core::Vec4;

constexpr float k_pi = std::numbers::pi_v<float>;
// In pixels: how long a handle is, and how near the pointer must be to one.
constexpr float k_length = 110.0f;
constexpr float k_reach = 9.0f;
// As parts of the length.
constexpr float k_middle = 0.13f;
constexpr float k_square_near = 0.3f;
constexpr float k_square_far = 0.5f;
constexpr int k_ring_pieces = 48;
constexpr float k_smallest_scale = 0.001f;

// Linear, so far from as pale as they look here.
constexpr std::array<Vec4, 3> k_colors{
    Vec4{0.9f, 0.02f, 0.03f, 1.0f}, Vec4{0.05f, 0.6f, 0.02f, 1.0f}, Vec4{0.02f, 0.12f, 1.0f, 1.0f}};
constexpr Vec4 k_middle_color{0.9f, 0.9f, 0.9f, 1.0f};
constexpr Vec4 k_active_color{1.0f, 0.6f, 0.0f, 1.0f};

enum class Mode { Move, Turn, Scale };
// Which part of the handles: one axis, the square between the two others, or the middle.
enum class Kind { Axis, Square, Middle };
struct Part {
    Kind kind = Kind::Axis;
    std::size_t axis = 0;

    bool operator==(const Part&) const = default;
};

// What a snap rounds to, and the others its button goes through.
struct Step {
    float value = 0.0f;
    std::vector<float> choices;

    void next() {
        const auto larger = std::ranges::upper_bound(choices, value + 1.0e-4f);
        value = larger == choices.end() ? choices.front() : *larger;
    }
    [[nodiscard]] float round(float number) const {
        return std::round(number / value) * value;
    }
};

float& component(Vec3& vector, std::size_t axis) {
    return axis == 0 ? vector.x : axis == 1 ? vector.y : vector.z;
}

Vec3 unit(std::size_t axis) {
    Vec3 vector;
    component(vector, axis) = 1.0f;
    return vector;
}

// How far along a line through `at` the pointer's ray comes nearest to it. Nothing when it looks
// nearly along the line.
std::optional<float> along(const Frame& frame, Vec3 at, Vec3 axis) {
    const float slant = core::dot(frame.direction, axis);
    const float apart = 1.0f - slant * slant;
    if (apart < 1.0e-3f) {
        return std::nullopt;
    }
    const Vec3 way = at - frame.eye;
    return (slant * core::dot(way, frame.direction) - core::dot(way, axis)) / apart;
}

std::optional<Vec3> on_plane(const Frame& frame, Vec3 at, Vec3 normal) {
    const float slant = core::dot(frame.direction, normal);
    if (std::abs(slant) < 1.0e-3f) {
        return std::nullopt;
    }
    const float distance = core::dot(at - frame.eye, normal) / slant;
    if (distance <= 0.0f) {
        return std::nullopt;
    }
    return frame.eye + frame.direction * distance;
}

// How far the pointer is from a piece of line, in pixels, and how far that is from the eye.
struct Near {
    float pixels = std::numeric_limits<float>::max();
    float depth = 0.0f;
};
Near near_piece(const Frame& frame, Vec3 from, Vec3 to) {
    const float length = core::length(to - from);
    if (length < 1.0e-8f) {
        return {};
    }
    const Vec3 axis = (to - from) / length;
    const Vec3 closest =
        from + axis * std::clamp(along(frame, from, axis).value_or(0.0f), 0.0f, length);
    const float depth = core::dot(closest - frame.eye, frame.direction);
    if (depth <= 0.0f) {
        return {};
    }
    const float apart = core::length(frame.eye + frame.direction * depth - closest);
    return {apart / (frame.pixel * depth), depth};
}

class HandlesTool final : public EditorTool {
public:
    HandlesTool(Step move, Step turn, Step scale)
        : m_move(std::move(move)), m_turn(std::move(turn)), m_scale(std::move(scale)) {}

    bool update(const Frame& frame, ToolScene& scene) override {
        if (m_dragged.has_value()) {
            if (frame.held) {
                drag(frame, scene);
            } else {
                scene.end_step();
                m_dragged.reset();
            }
        }
        const std::vector<Item> items = scene.selected();
        if (items.empty()) {
            if (m_dragged.has_value()) {
                scene.end_step();
                m_dragged.reset();
            }
            return false;
        }
        place_handles(frame, items.back());
        if (m_dragged.has_value()) {
            draw(scene, m_dragged);
            return true;
        }
        const std::optional<Part> over = part_under(frame);
        if (over.has_value() && frame.pressed) {
            grab(frame, scene, *over, items);
        }
        draw(scene, over);
        return over.has_value();
    }

    bool command(std::string_view name, ToolScene& scene) override {
        if (name == "cancel") {
            if (!m_dragged.has_value()) {
                return false;
            }
            scene.place(m_start);
            scene.end_step();
            m_dragged.reset();
            return true;
        }
        if (m_dragged.has_value()) {
            return false;
        }
        if (name == "move") {
            m_mode = Mode::Move;
        } else if (name == "turn") {
            m_mode = Mode::Turn;
        } else if (name == "scale") {
            m_mode = Mode::Scale;
        } else if (name == "own_axes") {
            m_own_axes = !m_own_axes;
        } else if (name == "snap") {
            m_snap = !m_snap;
        } else if (name == "drop") {
            return drop(scene);
        } else {
            return false;
        }
        return true;
    }

    void draw_options(debug_ui::DebugUi& ui) override {
        const auto mode = [&](const char* label, Mode chosen, const char* help) {
            // The mark says which is chosen, as buttons have no state of their own.
            const std::string text = m_mode == chosen ? std::format("[{}]", label) : label;
            if (ui.button(std::format("{}##tool.{}", text, label)) && !m_dragged.has_value()) {
                m_mode = chosen;
            }
            ui.tooltip(help);
            ui.same_line();
        };
        mode("Move", Mode::Move, "W. Drag an arrow or a square; the middle puts it on a surface");
        mode("Turn", Mode::Turn, "E. Drag a ring");
        mode("Scale", Mode::Scale, "R. Drag an axis, or the middle for all three");
        ui.checkbox("Own axes##tool", m_own_axes);
        ui.tooltip("X. Along the entity's own axes instead of the world's");
        ui.same_line();
        ui.checkbox("Snap##tool", m_snap);
        ui.tooltip("G. To round numbers. Hold Ctrl while dragging for the other way");
        ui.same_line();
        Step& step = m_mode == Mode::Move ? m_move : m_mode == Mode::Turn ? m_turn : m_scale;
        const char* const unit_name = m_mode == Mode::Move   ? " m"
                                      : m_mode == Mode::Turn ? " deg"
                                                             : "";
        if (ui.button(std::format("{:g}{}##tool.step", step.value, unit_name))) {
            step.next();
        }
        ui.tooltip("What Snap rounds to. Click for the next");
    }

private:
    // Where the handles of the main entity are.
    void place_handles(const Frame& frame, const Item& main) {
        m_center = core::transform_point(main.parent, main.position);
        // Scaling is always along an entity's own axes.
        const bool own = m_own_axes || m_mode == Mode::Scale;
        const Quat turned =
            own ? core::normalized(core::rotation_of(main.parent) * main.rotation) : Quat{};
        // While turning, the rings stay as they were.
        if (!m_dragged.has_value()) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                m_axes[axis] = core::rotate(turned, unit(axis));
            }
        }
        m_size = std::max(core::length(m_center - frame.eye) * frame.pixel * k_length, 1.0e-4f);
    }

    [[nodiscard]] std::array<Vec3, 4> square(std::size_t axis) const {
        const Vec3 a = m_axes[(axis + 1) % 3] * m_size;
        const Vec3 b = m_axes[(axis + 2) % 3] * m_size;
        return {m_center + a * k_square_near + b * k_square_near,
                m_center + a * k_square_far + b * k_square_near,
                m_center + a * k_square_far + b * k_square_far,
                m_center + a * k_square_near + b * k_square_far};
    }

    [[nodiscard]] Vec3 on_ring(std::size_t axis, int piece) const {
        const float angle = 2.0f * k_pi * static_cast<float>(piece) / k_ring_pieces;
        return m_center + (m_axes[(axis + 1) % 3] * std::cos(angle) +
                           m_axes[(axis + 2) % 3] * std::sin(angle)) *
                              m_size;
    }

    [[nodiscard]] std::optional<Part> part_under(const Frame& frame) const {
        if (m_mode != Mode::Turn) {
            const float depth = core::dot(m_center - frame.eye, frame.direction);
            if (depth > 0.0f &&
                core::length(frame.eye + frame.direction * depth - m_center) < m_size * k_middle) {
                return Part{.kind = Kind::Middle};
            }
        }
        std::optional<Part> best;
        float nearest = std::numeric_limits<float>::max();
        const auto consider = [&](Near near, Part part) {
            // Of those the pointer is on, the one in front.
            if (near.pixels <= k_reach && near.depth < nearest) {
                nearest = near.depth;
                best = part;
            }
        };
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (m_mode == Mode::Turn) {
                for (int piece = 0; piece < k_ring_pieces; ++piece) {
                    consider(near_piece(frame, on_ring(axis, piece), on_ring(axis, piece + 1)),
                             Part{Kind::Axis, axis});
                }
                continue;
            }
            // An axis that points at the eye can't be dragged.
            if (along(frame, m_center, m_axes[axis]).has_value()) {
                consider(near_piece(frame, m_center + m_axes[axis] * (m_size * k_middle),
                                    m_center + m_axes[axis] * m_size),
                         Part{Kind::Axis, axis});
            }
            if (m_mode == Mode::Move) {
                if (const auto point = on_plane(frame, m_center, m_axes[axis])) {
                    const Vec3 from = *point - m_center;
                    const float a = core::dot(from, m_axes[(axis + 1) % 3]) / m_size;
                    const float b = core::dot(from, m_axes[(axis + 2) % 3]) / m_size;
                    if (std::min(a, b) >= k_square_near && std::max(a, b) <= k_square_far) {
                        consider(Near{0.0f, core::length(*point - frame.eye)},
                                 Part{Kind::Square, axis});
                    }
                }
            }
        }
        return best;
    }

    // A line across the view, for dragging the middle of the scale handle and a ring seen from its
    // side.
    [[nodiscard]] static Vec3 across(const Frame& frame, Vec3 center) {
        const Vec3 forward = core::normalized(center - frame.eye);
        const Vec3 right = core::cross(forward, Vec3{0.0f, 1.0f, 0.0f});
        return core::length(right) < 1.0e-3f ? Vec3{1.0f, 0.0f, 0.0f} : core::normalized(right);
    }

    void grab(const Frame& frame, ToolScene& scene, Part part, const std::vector<Item>& items) {
        m_start = items;
        m_start_center = m_center;
        m_start_size = m_size;
        m_start_bounds = scene.bounds();
        m_line = m_axes[part.axis];
        m_from_plane = false;
        if (m_mode == Mode::Scale && part.kind == Kind::Middle) {
            m_line = across(frame, m_center);
        }
        if (m_mode == Mode::Turn) {
            // From where the pointer is on the ring's plane, unless the ring is seen from its side.
            // Then along the ring where it was taken.
            const auto point = on_plane(frame, m_center, m_line);
            if (point.has_value() && std::abs(core::dot(frame.direction, m_line)) > 0.2f) {
                m_from_plane = true;
                m_start_point = *point;
            } else {
                Vec3 taken = on_ring(part.axis, 0);
                float nearest = std::numeric_limits<float>::max();
                for (int piece = 0; piece < k_ring_pieces; ++piece) {
                    const Near near =
                        near_piece(frame, on_ring(part.axis, piece), on_ring(part.axis, piece + 1));
                    if (near.pixels <= k_reach && near.depth < nearest) {
                        nearest = near.depth;
                        taken = on_ring(part.axis, piece);
                    }
                }
                m_start_point = taken;
                m_line = core::normalized(core::cross(m_axes[part.axis], taken - m_center));
            }
        } else if (m_mode == Mode::Move && part.kind == Kind::Square) {
            const auto point = on_plane(frame, m_center, m_line);
            if (!point.has_value()) {
                return;
            }
            m_start_point = *point;
        }
        const Vec3 origin = m_mode == Mode::Turn ? m_start_point : m_center;
        m_start_along = along(frame, origin, m_line).value_or(0.0f);
        m_dragged = part;
        scene.begin_step();
    }

    void drag(const Frame& frame, ToolScene& scene) {
        const bool snap = m_snap != frame.flip_snap;
        std::vector<Item> items = m_start;
        const bool done = m_mode == Mode::Move   ? move(frame, scene, snap, items)
                          : m_mode == Mode::Turn ? turn(frame, snap, items)
                                                 : resize(frame, snap, items);
        // When the pointer means nothing, such as past the horizon, all stays where it is.
        if (done) {
            scene.place(items);
        }
    }

    bool move(const Frame& frame, const ToolScene& scene, bool snap,
              std::vector<Item>& items) const {
        Vec3 by;
        // Along an axis that is the world's, to round places, so that things line up. Along others,
        // by round distances.
        const auto snapped = [&](Vec3 axis, float distance) {
            if (!snap) {
                return distance;
            }
            const float at = m_own_axes ? 0.0f : core::dot(m_start_center, axis);
            return m_move.round(at + distance) - at;
        };
        if (m_dragged->kind == Kind::Axis) {
            const auto now = along(frame, m_start_center, m_line);
            if (!now.has_value()) {
                return false;
            }
            by = m_line * snapped(m_line, *now - m_start_along);
        } else if (m_dragged->kind == Kind::Square) {
            const auto now = on_plane(frame, m_start_center, m_line);
            if (!now.has_value()) {
                return false;
            }
            for (const std::size_t next : {1U, 2U}) {
                const Vec3 axis = m_axes[(m_dragged->axis + next) % 3];
                by = by + axis * snapped(axis, core::dot(*now - m_start_point, axis));
            }
        } else {
            const auto to = on_surface(frame, scene, snap);
            if (!to.has_value()) {
                return false;
            }
            by = *to - m_start_center;
        }
        move_by(items, by);
        return true;
    }

    static void move_by(std::vector<Item>& items, Vec3 by) {
        for (Item& item : items) {
            const Mat4 back = core::inverse(item.parent).value_or(Mat4{});
            item.position = item.position + core::transform_direction(back, by);
        }
    }

    // Where the middle goes so that the selected ones stand on what is under the pointer, or slide
    // at their height where there is nothing.
    [[nodiscard]] std::optional<Vec3> on_surface(const Frame& frame, const ToolScene& scene,
                                                 bool snap) const {
        Vec3 normal{0.0f, 1.0f, 0.0f};
        Vec3 point;
        float above = 0.0f;
        if (const auto surface = scene.surface(frame.eye, frame.direction)) {
            point = surface->point;
            normal = surface->normal;
            above = height_over(normal);
        } else if (const auto flat = on_plane(frame, m_start_center, normal)) {
            point = *flat;
        } else {
            return std::nullopt;
        }
        Vec3 to = point + normal * above;
        if (snap) {
            // Across the surface only, then back onto it.
            const std::array<float, 3> facing{std::abs(normal.x), std::abs(normal.y),
                                              std::abs(normal.z)};
            const auto most =
                static_cast<std::size_t>(std::ranges::max_element(facing) - facing.begin());
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (axis != most) {
                    component(to, axis) = m_move.round(component(to, axis));
                }
            }
            to = to + normal * (core::dot(point - to, normal) + above);
        }
        return to;
    }

    // How far the middle is from the side of the box that faces against `normal`.
    [[nodiscard]] float height_over(Vec3 normal) const {
        if (m_start_bounds.empty()) {
            return 0.0f;
        }
        const Vec3 lowest{normal.x > 0.0f ? m_start_bounds.min.x : m_start_bounds.max.x,
                          normal.y > 0.0f ? m_start_bounds.min.y : m_start_bounds.max.y,
                          normal.z > 0.0f ? m_start_bounds.min.z : m_start_bounds.max.z};
        return core::dot(m_start_center - lowest, normal);
    }

    bool turn(const Frame& frame, bool snap, std::vector<Item>& items) const {
        const Vec3 axis = m_axes[m_dragged->axis];
        float angle = 0.0f;
        if (m_from_plane) {
            const auto now = on_plane(frame, m_start_center, axis);
            if (!now.has_value()) {
                return false;
            }
            const Vec3 from = m_start_point - m_start_center;
            const Vec3 to = *now - m_start_center;
            angle = std::atan2(core::dot(core::cross(from, to), axis), core::dot(from, to));
        } else {
            const auto now = along(frame, m_start_point, m_line);
            if (!now.has_value()) {
                return false;
            }
            angle = (*now - m_start_along) / m_start_size;
        }
        if (snap) {
            angle = m_turn.round(angle * 180.0f / k_pi) * k_pi / 180.0f;
        }
        const Quat by = core::quat_from_axis_angle(axis, angle);
        for (Item& item : items) {
            const Mat4 back = core::inverse(item.parent).value_or(Mat4{});
            const Vec3 at = core::transform_point(item.parent, item.position);
            item.position =
                core::transform_point(back, m_start_center + core::rotate(by, at - m_start_center));
            const Quat parent = core::rotation_of(item.parent);
            item.rotation = core::normalized(core::conjugate(parent) * by * parent * item.rotation);
        }
        return true;
    }

    bool resize(const Frame& frame, bool snap, std::vector<Item>& items) const {
        const auto now = along(frame, m_start_center, m_line);
        if (!now.has_value()) {
            return false;
        }
        const bool all = m_dragged->kind == Kind::Middle;
        float factor = 0.0f;
        if (all) {
            factor = 1.0f + (*now - m_start_along) / m_start_size;
            if (snap) {
                factor = std::max(m_scale.round(factor), m_scale.value);
            }
        } else {
            factor = *now / std::max(m_start_along, 1.0e-4f);
            Vec3 main = m_start.back().scale;
            const float start = component(main, m_dragged->axis);
            if (snap && std::abs(start) > k_smallest_scale) {
                factor = std::max(m_scale.round(std::abs(start) * factor), m_scale.value) /
                         std::abs(start);
            }
        }
        factor = std::max(factor, k_smallest_scale);
        for (Item& item : items) {
            if (all) {
                item.scale = item.scale * factor;
                const Mat4 back = core::inverse(item.parent).value_or(Mat4{});
                const Vec3 at = core::transform_point(item.parent, item.position);
                item.position =
                    core::transform_point(back, m_start_center + (at - m_start_center) * factor);
            } else {
                component(item.scale, m_dragged->axis) *= factor;
            }
        }
        return true;
    }

    // Straight down onto what is below.
    static bool drop(ToolScene& scene) {
        std::vector<Item> items = scene.selected();
        if (items.empty()) {
            return false;
        }
        const core::Aabb box = scene.bounds();
        Vec3 from = core::transform_point(items.back().parent, items.back().position);
        float bottom = from.y;
        if (!box.empty()) {
            from = (box.min + box.max) * 0.5f;
            bottom = box.min.y;
        }
        const auto below = scene.surface(from, Vec3{0.0f, -1.0f, 0.0f});
        if (!below.has_value()) {
            return false;
        }
        move_by(items, Vec3{0.0f, below->point.y - bottom, 0.0f});
        scene.begin_step();
        scene.place(items);
        scene.end_step();
        return true;
    }

    void draw(ToolScene& scene, std::optional<Part> active) const {
        const auto color = [&](Part part) {
            return active == part              ? k_active_color
                   : part.kind == Kind::Middle ? k_middle_color
                                               : k_colors[part.axis];
        };
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const Vec4 own = color(Part{Kind::Axis, axis});
            if (m_mode == Mode::Turn) {
                for (int piece = 0; piece < k_ring_pieces; ++piece) {
                    const Vec3 from = on_ring(axis, piece);
                    const Vec3 to = on_ring(axis, piece + 1);
                    draw_thick(scene, from, to, core::normalized(from - m_center), m_axes[axis],
                               own);
                }
                continue;
            }
            const Vec3 along_it = m_axes[axis];
            const Vec3 end = m_center + along_it * m_size;
            const Vec3 side = m_axes[(axis + 1) % 3] * (m_size * 0.045f);
            const Vec3 other = m_axes[(axis + 2) % 3] * (m_size * 0.045f);
            draw_thick(scene, m_center + along_it * (m_size * k_middle), end,
                       m_axes[(axis + 1) % 3], m_axes[(axis + 2) % 3], own);
            if (m_mode == Mode::Move) {
                // An arrow's head.
                const Vec3 neck = m_center + along_it * (m_size * 0.84f);
                for (const Vec3 out : {side, side * -1.0f, other, other * -1.0f}) {
                    scene.line(neck + out, end, own);
                }
                draw_ring_of(scene, {neck + side, neck + other, neck - side, neck - other}, own);
                draw_ring_of(scene, square(axis), color(Part{Kind::Square, axis}));
            } else {
                // A small block.
                draw_block(scene, end, side, other, along_it * (m_size * 0.045f), own);
            }
        }
        if (m_mode != Mode::Turn) {
            const float half = m_size * 0.05f;
            draw_block(scene, m_center, m_axes[0] * half, m_axes[1] * half, m_axes[2] * half,
                       color(Part{Kind::Middle, 0}));
        }
    }

    // Lines are one pixel wide, so this draws several beside each other.
    void draw_thick(ToolScene& scene, Vec3 from, Vec3 to, Vec3 side, Vec3 other, Vec4 color) const {
        const float pixel = m_size / k_length;
        scene.line(from, to, color);
        for (const Vec3 out : {side * pixel, side * -pixel, other * pixel, other * -pixel}) {
            scene.line(from + out, to + out, color);
        }
    }

    static void draw_ring_of(ToolScene& scene, const std::array<Vec3, 4>& corners, Vec4 color) {
        for (std::size_t corner = 0; corner < 4; ++corner) {
            scene.line(corners[corner], corners[(corner + 1) % 4], color);
        }
    }

    static void draw_block(ToolScene& scene, Vec3 center, Vec3 x, Vec3 y, Vec3 z, Vec4 color) {
        const std::array<Vec3, 4> near{center - x - y - z, center + x - y - z, center + x + y - z,
                                       center - x + y - z};
        const std::array<Vec3, 4> far{center - x - y + z, center + x - y + z, center + x + y + z,
                                      center - x + y + z};
        draw_ring_of(scene, near, color);
        draw_ring_of(scene, far, color);
        for (std::size_t corner = 0; corner < 4; ++corner) {
            scene.line(near[corner], far[corner], color);
        }
    }

    Step m_move;
    Step m_turn;
    Step m_scale;
    Mode m_mode = Mode::Move;
    bool m_own_axes = false;
    bool m_snap = false;

    Vec3 m_center;
    std::array<Vec3, 3> m_axes{Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                               Vec3{0.0f, 0.0f, 1.0f}};
    float m_size = 1.0f;

    // The drag: what is dragged, and how everything was when it began.
    std::optional<Part> m_dragged;
    std::vector<Item> m_start;
    Vec3 m_start_center;
    float m_start_size = 1.0f;
    core::Aabb m_start_bounds;
    Vec3 m_line;
    Vec3 m_start_point;
    float m_start_along = 0.0f;
    bool m_from_plane = false;
};

core::Result<Step> read_step(const core::Config& config, std::string_view key, float value,
                             std::vector<float> choices) {
    const std::string name = std::format("editor_tool.handles.{}", key);
    if (config.contains(name)) {
        const auto given = config.get_float(name);
        if (!given.has_value() || !(*given > 0.0) || !(*given <= 1000.0)) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Setting '{}' must be a number above 0, up to 1000", name)};
        }
        value = static_cast<float>(*given);
        if (std::ranges::none_of(
                choices, [&](float choice) { return std::abs(choice - value) < 1.0e-4f; })) {
            choices.push_back(value);
            std::ranges::sort(choices);
        }
    }
    return Step{value, std::move(choices)};
}

core::Result<std::unique_ptr<EditorTool>> create(const core::Config& config) {
    auto move = read_step(config, "move", 0.25f, {0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 2.0f});
    if (!move.has_value()) {
        return move.error();
    }
    auto turn = read_step(config, "turn", 15.0f, {5.0f, 15.0f, 45.0f, 90.0f});
    if (!turn.has_value()) {
        return turn.error();
    }
    auto scale = read_step(config, "scale", 0.1f, {0.05f, 0.1f, 0.25f, 0.5f});
    if (!scale.has_value()) {
        return scale.error();
    }
    return std::unique_ptr<EditorTool>{std::make_unique<HandlesTool>(
        std::move(move).value(), std::move(turn).value(), std::move(scale).value())};
}

} // namespace

[[nodiscard]] core::Result<void> register_editor_tool_handles(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<EditorTool>{.name = "handles", .create = &create});
}

} // namespace dream::modules
