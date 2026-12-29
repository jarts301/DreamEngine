// Looks from the place the camera is in through its openings into the next ones, and from there
// through theirs. Each opening narrows the view to the rectangle it takes up on the screen, so a
// place two doors away is seen only where both doors line up.

#include "dream/core/module_registry.h"
#include "dream/visibility/visibility.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

namespace dream::modules {
namespace {

using namespace visibility;
using core::Aabb;
using core::Mat4;
using core::Vec3;
using core::Vec4;

// A camera this near a wall or an opening, in meters, is taken to be on both of its sides, as it
// draws nothing nearer than about this.
constexpr float k_margin = 0.1f;

// Part of the screen, from -1 to 1 each way.
struct Rect {
    float left = -1.0f;
    float bottom = -1.0f;
    float right = 1.0f;
    float top = 1.0f;

    [[nodiscard]] bool empty() const {
        return left >= right || bottom >= top;
    }
    [[nodiscard]] bool holds(const Rect& other) const {
        return left <= other.left && bottom <= other.bottom && right >= other.right &&
               top >= other.top;
    }
};

Rect overlap(const Rect& a, const Rect& b) {
    return Rect{std::max(a.left, b.left), std::max(a.bottom, b.bottom), std::min(a.right, b.right),
                std::min(a.top, b.top)};
}

Rect around(const Rect& a, const Rect& b) {
    return Rect{std::min(a.left, b.left), std::min(a.bottom, b.bottom), std::max(a.right, b.right),
                std::max(a.top, b.top)};
}

bool near_to(const Aabb& box, Vec3 point) {
    return point.x >= box.min.x - k_margin && point.x <= box.max.x + k_margin &&
           point.y >= box.min.y - k_margin && point.y <= box.max.y + k_margin &&
           point.z >= box.min.z - k_margin && point.z <= box.max.z + k_margin;
}

// The part of the screen a box takes up, and nothing when it is behind the camera.
std::optional<Rect> on_screen(const Mat4& view_projection, const Aabb& box) {
    std::array<Vec4, 8> corners{};
    for (std::size_t index = 0; index < corners.size(); ++index) {
        corners[index] = view_projection * Vec4{(index & 1U) != 0 ? box.max.x : box.min.x,
                                                (index & 2U) != 0 ? box.max.y : box.min.y,
                                                (index & 4U) != 0 ? box.max.z : box.min.z, 1.0f};
    }
    // w is how far a corner is in front of the camera. Edges that go behind it are cut just before.
    constexpr float k_front = 1e-3f;
    std::optional<Rect> rect;
    const auto add = [&](const Vec4& point) {
        const float x = point.x / point.w;
        const float y = point.y / point.w;
        const Rect dot{x, y, x, y};
        rect = rect.has_value() ? around(*rect, dot) : dot;
    };
    for (std::size_t from = 0; from < corners.size(); ++from) {
        const Vec4& a = corners[from];
        if (a.w >= k_front) {
            add(a);
        }
        for (const std::size_t axis : {1U, 2U, 4U}) {
            const std::size_t to = from | axis;
            const Vec4& b = corners[to];
            if (to == from || (a.w >= k_front) == (b.w >= k_front)) {
                continue;
            }
            const float along = (k_front - a.w) / (b.w - a.w);
            Vec4 cut = a + (b - a) * along;
            cut.w = k_front;
            add(cut);
        }
    }
    return rect;
}

// What the camera sees through a part of its screen.
core::Frustum through(const Mat4& view_projection, const Rect& rect) {
    // The matrix that would fill the screen with that part.
    const float width = rect.right - rect.left;
    const float height = rect.top - rect.bottom;
    Mat4 crop;
    crop.columns[0].x = 2.0f / width;
    crop.columns[1].y = 2.0f / height;
    crop.columns[3].x = -(rect.right + rect.left) / width;
    crop.columns[3].y = -(rect.top + rect.bottom) / height;
    return core::frustum_from(crop * view_projection);
}

class PortalsVisibility final : public Visibility {
public:
    void set_places(std::vector<Aabb> places, std::vector<Opening> openings) override {
        m_places = std::move(places);
        m_openings = std::move(openings);
        m_open.assign(m_openings.size(), true);
        m_doors.assign(m_places.size(), {});
        for (std::uint32_t index = 0; index < m_openings.size(); ++index) {
            const Opening& opening = m_openings[index];
            if (opening.from < m_places.size() && opening.to < m_places.size() &&
                opening.from != opening.to) {
                m_doors[opening.from].push_back(index);
                m_doors[opening.to].push_back(index);
            }
        }
    }

    void set_open(std::uint32_t opening, bool open) override {
        if (opening < m_open.size()) {
            m_open[opening] = open;
        }
    }

    void find(const View& view, std::span<SeenPlace> seen) override {
        m_rects.assign(m_places.size(), std::nullopt);
        m_waiting.clear();
        for (std::uint32_t place = 0; place < m_places.size(); ++place) {
            if (near_to(m_places[place], view.eye)) {
                m_rects[place] = Rect{};
                m_waiting.push_back(place);
            }
        }
        const std::size_t count = std::min(seen.size(), m_places.size());
        if (m_waiting.empty()) {
            // From outside of them all, nothing is known about what hides what.
            const core::Frustum all = core::frustum_from(view.view_projection);
            std::ranges::fill(seen, SeenPlace{.seen = true, .through = all});
            return;
        }

        // Each opening's part of the screen stays the same however it is reached.
        m_shown.assign(m_openings.size(), std::nullopt);
        for (std::uint32_t index = 0; index < m_openings.size(); ++index) {
            if (!m_open[index]) {
                continue;
            }
            const Aabb& box = m_openings[index].bounds;
            m_shown[index] = box.empty() || near_to(box, view.eye)
                                 ? std::optional(Rect{})
                                 : on_screen(view.view_projection, box);
        }
        // A place is looked through again only when more of it is seen. Its rectangle can only
        // take its sides from the openings', so this ends.
        while (!m_waiting.empty()) {
            const std::uint32_t place = m_waiting.back();
            m_waiting.pop_back();
            const Rect from = *m_rects[place];
            for (const std::uint32_t index : m_doors[place]) {
                if (!m_shown[index].has_value()) {
                    continue;
                }
                const Rect part = overlap(from, *m_shown[index]);
                if (part.empty()) {
                    continue;
                }
                const Opening& opening = m_openings[index];
                const std::uint32_t next = opening.from == place ? opening.to : opening.from;
                std::optional<Rect>& known = m_rects[next];
                if (known.has_value() && known->holds(part)) {
                    continue;
                }
                known = known.has_value() ? around(*known, part) : part;
                m_waiting.push_back(next);
            }
        }

        for (std::size_t place = 0; place < count; ++place) {
            const std::optional<Rect>& rect = m_rects[place];
            seen[place] = rect.has_value() ? SeenPlace{true, through(view.view_projection, *rect)}
                                           : SeenPlace{};
        }
    }

private:
    std::vector<Aabb> m_places;
    std::vector<Opening> m_openings;
    std::vector<bool> m_open;
    // The openings of each place.
    std::vector<std::vector<std::uint32_t>> m_doors;
    // Kept to reuse their memory: the part of the screen each place is seen in, and that each
    // opening takes up, and the places to look on from.
    std::vector<std::optional<Rect>> m_rects;
    std::vector<std::optional<Rect>> m_shown;
    std::vector<std::uint32_t> m_waiting;
};

core::Result<std::unique_ptr<Visibility>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Visibility>{std::make_unique<PortalsVisibility>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_visibility_portals(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Visibility>{.name = "portals", .create = &create});
}

} // namespace dream::modules
