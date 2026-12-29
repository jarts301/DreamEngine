#include "dream/runtime/sight.h"

#include "dream/core/profile.h"
#include "dream/runtime/app.h"

#include <utility>

namespace dream::runtime {
namespace {

bool overlap(const core::Aabb& a, const core::Aabb& b) {
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y &&
           a.min.z <= b.max.z && a.max.z >= b.min.z;
}

} // namespace

core::Result<void> Sight::initialize(App& app) {
    core::Result<std::unique_ptr<visibility::Visibility>> module =
        app.create_module<visibility::Visibility>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(std::move(module).value());
}

core::Result<void> Sight::initialize(std::unique_ptr<visibility::Visibility> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Sight needs a visibility module"};
    }
    m_visibility = std::move(module);
    set_places({}, {});
    return {};
}

void Sight::set_places(std::vector<core::Aabb> places, std::vector<visibility::Opening> openings) {
    if (m_visibility == nullptr) {
        return;
    }
    m_places = std::move(places);
    m_seen.assign(m_places.size(), visibility::SeenPlace{});
    m_has_openings = !openings.empty();
    m_looked = false;
    m_visibility->set_places(m_places, std::move(openings));
}

void Sight::set_open(std::uint32_t opening, bool open) {
    if (m_visibility != nullptr) {
        m_visibility->set_open(opening, open);
    }
}

void Sight::look(const visibility::View& view) {
    if (!m_has_openings) {
        return;
    }
    DREAM_PROFILE_ZONE("Sight");
    m_visibility->find(view, m_seen);
    m_looked = true;
}

bool Sight::sees(const core::Aabb& box) const {
    if (!m_looked || box.empty()) {
        return true;
    }
    bool anywhere = false;
    for (std::size_t place = 0; place < m_places.size(); ++place) {
        if (!overlap(m_places[place], box)) {
            continue;
        }
        if (m_seen[place].seen && core::intersects(m_seen[place].through, box)) {
            return true;
        }
        anywhere = true;
    }
    return !anywhere;
}

bool Sight::sees_place(std::uint32_t place) const {
    return !m_looked || place >= m_seen.size() || m_seen[place].seen;
}

} // namespace dream::runtime
