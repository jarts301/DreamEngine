// Loads the area the viewer is in and those a few doors away, the nearest first, and lets go of the
// others some seconds after they fall behind, so that turning back at a door loads nothing.

#include "dream/core/module_registry.h"
#include "dream/level_streaming/level_streaming.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dream::modules {
namespace {

using namespace level_streaming;

struct Settings {
    // How many doors ahead to load.
    std::uint32_t doors = 1;
    // Also load areas this near, in meters, through doors or not, such as for those seen from
    // afar. 0 for none.
    float distance = 0.0f;
    // How long to keep an area that is no longer near.
    float keep_seconds = 10.0f;
};

float distance_to(const core::Aabb& box, core::Vec3 point) {
    const core::Vec3 nearest{std::clamp(point.x, box.min.x, box.max.x),
                             std::clamp(point.y, box.min.y, box.max.y),
                             std::clamp(point.z, box.min.z, box.max.z)};
    return core::length(point - nearest);
}

class AreasLevelStreaming final : public LevelStreaming {
public:
    explicit AreasLevelStreaming(Settings settings) : m_settings(settings) {}

    void set_areas(std::vector<Area> areas) override {
        m_areas = std::move(areas);
        // Nothing is worth keeping before the viewer was near it.
        m_away.assign(m_areas.size(), std::numeric_limits<float>::infinity());
        m_hops.assign(m_areas.size(), k_unreached);
        m_current.reset();
        // Another level's areas may have the same numbers.
        m_counted_from.reset();
        // Doors go both ways, even if only one side names them.
        std::vector<std::vector<std::uint32_t>> doors(m_areas.size());
        for (std::uint32_t from = 0; from < m_areas.size(); ++from) {
            for (const std::uint32_t to : m_areas[from].doors) {
                if (to < m_areas.size() && to != from) {
                    doors[from].push_back(to);
                    doors[to].push_back(from);
                }
            }
        }
        for (std::size_t index = 0; index < m_areas.size(); ++index) {
            m_areas[index].doors = std::move(doors[index]);
        }
    }

    void update(core::Vec3 viewer, float seconds, std::span<AreaWish> wishes) override {
        // Between areas, such as in the thickness of a wall, the last one still counts.
        if (const auto here = area_at(m_areas, viewer)) {
            m_current = here;
        }
        count_doors();
        const std::size_t count = std::min(wishes.size(), m_areas.size());
        for (std::size_t index = 0; index < count; ++index) {
            const bool through_doors = m_hops[index] <= m_settings.doors;
            const float distance = distance_to(m_areas[index].bounds, viewer);
            // An area that overlaps the current one is here too.
            const bool close_by = distance <= m_settings.distance;
            if (through_doors || close_by) {
                m_away[index] = 0.0f;
                // By doors, then by distance.
                const float hops =
                    static_cast<float>(through_doors ? m_hops[index] : m_settings.doors + 1);
                wishes[index] = AreaWish{Wish::Load, -hops - distance / (1.0f + distance)};
                continue;
            }
            m_away[index] += seconds;
            wishes[index] =
                AreaWish{m_away[index] < m_settings.keep_seconds ? Wish::Keep : Wish::Unload};
        }
    }

private:
    static constexpr std::uint32_t k_unreached = std::numeric_limits<std::uint32_t>::max();

    // How many doors each area is from the current one.
    void count_doors() {
        if (m_current == m_counted_from) {
            return;
        }
        m_counted_from = m_current;
        std::ranges::fill(m_hops, k_unreached);
        if (!m_current.has_value()) {
            return;
        }
        std::deque<std::uint32_t> open{*m_current};
        m_hops[*m_current] = 0;
        while (!open.empty()) {
            const std::uint32_t from = open.front();
            open.pop_front();
            for (const std::uint32_t to : m_areas[from].doors) {
                if (m_hops[to] == k_unreached) {
                    m_hops[to] = m_hops[from] + 1;
                    open.push_back(to);
                }
            }
        }
    }

    Settings m_settings;
    std::vector<Area> m_areas;
    // Seconds since each was last near.
    std::vector<float> m_away;
    std::vector<std::uint32_t> m_hops;
    std::optional<std::uint32_t> m_current;
    std::optional<std::uint32_t> m_counted_from;
};

core::Result<std::unique_ptr<LevelStreaming>> create(const core::Config& config) {
    Settings settings;
    const auto invalid = [](std::string_view key, std::string_view what) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'level_streaming.areas.{}' must be {}", key, what)};
    };
    if (config.contains("level_streaming.areas.doors")) {
        const auto doors = config.get_int("level_streaming.areas.doors");
        if (!doors.has_value() || *doors < 0 || *doors > 1000) {
            return invalid("doors", "a whole number from 0 to 1000");
        }
        settings.doors = static_cast<std::uint32_t>(*doors);
    }
    for (const auto& [key, into] : {std::pair{"distance", &settings.distance},
                                    std::pair{"keep_seconds", &settings.keep_seconds}}) {
        const std::string name = std::format("level_streaming.areas.{}", key);
        if (!config.contains(name)) {
            continue;
        }
        const auto value = config.get_float(name);
        if (!value.has_value() || !(*value >= 0.0) || !std::isfinite(*value)) {
            return invalid(key, "a number, 0 or more");
        }
        *into = static_cast<float>(*value);
    }
    return std::unique_ptr<LevelStreaming>{std::make_unique<AreasLevelStreaming>(settings)};
}

} // namespace

[[nodiscard]] core::Result<void> register_level_streaming_areas(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<LevelStreaming>{.name = "areas", .create = &create});
}

} // namespace dream::modules
