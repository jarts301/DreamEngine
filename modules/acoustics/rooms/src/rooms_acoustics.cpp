// Sound finds its way from room to room through the openings between them (ADR 0181). It is heard
// from the last of them, as far away as the whole way is long, and is duller and quieter for each
// corner and half closed door. What has no such way, or a much longer one, is heard through the
// wall.

#include "dream/acoustics/acoustics.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace acoustics;
using core::Vec3;

struct Settings {
    // How loud a sound is through a wall, through a closed door, and behind something in the same
    // room, and above which tone the first two are muffled.
    float wall = 0.12f;
    float door = 0.25f;
    float behind = 0.7f;
    float muffled = 450.0f;
};

// Where nothing is muffled, in hertz.
constexpr float k_clear = 18000.0f;
// What is left of the tones behind something, and around a sharp corner.
constexpr float k_behind = 3000.0f;
constexpr float k_around = 2500.0f;
constexpr float k_corner = 0.6f;
// How long a change takes, in seconds.
constexpr float k_smooth = 0.12f;
// Away from this far, a sound echoes as much as the room has it do. Up close, half as much.
constexpr float k_far = 10.0f;
constexpr std::size_t k_none = std::numeric_limits<std::size_t>::max();

bool inside(const core::Aabb& box, Vec3 p) {
    return p.x >= box.min.x && p.x <= box.max.x && p.y >= box.min.y && p.y <= box.max.y &&
           p.z >= box.min.z && p.z <= box.max.z;
}

float volume_of(const core::Aabb& box) {
    const Vec3 size = box.max - box.min;
    return size.x * size.y * size.z;
}

Vec3 middle(const core::Aabb& box) {
    return (box.min + box.max) * 0.5f;
}

// Where a straight line from `a` to `b` goes through an opening, or passes nearest to it.
Vec3 through(const core::Aabb& box, Vec3 a, Vec3 b) {
    const Vec3 way = b - a;
    const float squared = core::dot(way, way);
    const float along =
        squared > 1e-6f ? std::clamp(core::dot(middle(box) - a, way) / squared, 0.0f, 1.0f) : 0.0f;
    const Vec3 at = a + way * along;
    return {std::clamp(at.x, box.min.x, box.max.x), std::clamp(at.y, box.min.y, box.max.y),
            std::clamp(at.z, box.min.z, box.max.z)};
}

// Between two tones, as the ear has it.
float between(float low, float high, float part) {
    return low * std::pow(high / low, part);
}

class RoomsAcoustics final : public Acoustics {
public:
    explicit RoomsAcoustics(Settings settings) : m_settings(settings) {}

    void set_rooms(std::span<const Room> rooms, std::span<const Opening> openings) override {
        m_rooms.assign(rooms.begin(), rooms.end());
        m_openings.clear();
        for (const Opening& opening : openings) {
            const auto known = [&](std::uint32_t room) {
                return room == k_outside || room < m_rooms.size();
            };
            if (known(opening.from) && known(opening.to) && opening.from != opening.to) {
                m_openings.push_back(opening);
            }
        }
    }

    Echo update(float seconds, Vec3 listener, std::span<const Source> sources,
                std::span<Heard> heard, Walls& walls) override {
        const std::uint32_t here = room_at(listener);
        find_ways(listener, here);
        const float part = seconds > 0.0f ? 1.0f - std::exp(-seconds / k_smooth) : 0.0f;

        for (std::size_t i = 0; i < sources.size(); ++i) {
            const Heard aim = hear(listener, here, sources[i].position, walls);
            const auto [found, added] = m_last.try_emplace(sources[i].id);
            Known& known = found->second;
            known.seen = true;
            if (added) {
                known.heard = aim;
            } else {
                Heard& now = known.heard;
                now.position = now.position + (aim.position - now.position) * part;
                now.volume += (aim.volume - now.volume) * part;
                now.low_pass = between(now.low_pass, aim.low_pass, part);
                now.echo += (aim.echo - now.echo) * part;
            }
            heard[i] = known.heard;
            if (heard[i].low_pass >= k_clear * 0.98f) {
                heard[i].low_pass = 0.0f;
            }
        }
        std::erase_if(m_last, [](auto& entry) { return !std::exchange(entry.second.seen, false); });

        const Echo aim = here == k_outside ? m_echo // What still echoes goes on as it was.
                                           : Echo{m_rooms[here].seconds, m_rooms[here].softness};
        m_echo.seconds += (aim.seconds - m_echo.seconds) * part;
        m_echo.softness += (aim.softness - m_echo.softness) * part;
        if (std::exchange(m_first, false)) {
            m_echo = aim;
        }
        return m_echo;
    }

    [[nodiscard]] Heard hear(Vec3 listener, Vec3 source, Walls& walls) override {
        const std::uint32_t here = room_at(listener);
        find_ways(listener, here);
        Heard heard = hear(listener, here, source, walls);
        if (heard.low_pass >= k_clear * 0.98f) {
            heard.low_pass = 0.0f;
        }
        return heard;
    }

private:
    struct Known {
        Heard heard;
        bool seen = false;
    };

    // How the sound of an opening comes to the listener.
    struct Way {
        float cost = std::numeric_limits<float>::infinity();
        // The next opening toward the listener, if any.
        std::size_t next = k_none;
        bool done = false;
    };

    // The smallest one, so that a closet can be inside of a hall.
    [[nodiscard]] std::uint32_t room_at(Vec3 point) const {
        std::uint32_t best = k_outside;
        for (std::uint32_t i = 0; i < m_rooms.size(); ++i) {
            if (inside(m_rooms[i].bounds, point) &&
                (best == k_outside ||
                 volume_of(m_rooms[i].bounds) < volume_of(m_rooms[best].bounds))) {
                best = i;
            }
        }
        return best;
    }

    [[nodiscard]] static bool touches(const Opening& opening, std::uint32_t room) {
        return opening.from == room || opening.to == room;
    }

    // A closed door makes a way as good as so many meters longer.
    [[nodiscard]] static float hold_up(const Opening& opening) {
        return (1.0f - std::clamp(opening.open, 0.0f, 1.0f)) * 15.0f;
    }

    // The best way from every opening to the listener, nearest first.
    void find_ways(Vec3 listener, std::uint32_t here) {
        m_ways.assign(m_openings.size(), {});
        for (std::size_t i = 0; i < m_openings.size(); ++i) {
            if (touches(m_openings[i], here)) {
                m_ways[i].cost =
                    core::length(middle(m_openings[i].bounds) - listener) + hold_up(m_openings[i]);
            }
        }
        while (true) {
            std::size_t best = k_none;
            for (std::size_t i = 0; i < m_ways.size(); ++i) {
                if (!m_ways[i].done && std::isfinite(m_ways[i].cost) &&
                    (best == k_none || m_ways[i].cost < m_ways[best].cost)) {
                    best = i;
                }
            }
            if (best == k_none) {
                return;
            }
            m_ways[best].done = true;
            for (std::size_t i = 0; i < m_openings.size(); ++i) {
                if (m_ways[i].done || !(touches(m_openings[i], m_openings[best].from) ||
                                        touches(m_openings[i], m_openings[best].to))) {
                    continue;
                }
                const float cost =
                    m_ways[best].cost + hold_up(m_openings[i]) +
                    core::length(middle(m_openings[i].bounds) - middle(m_openings[best].bounds));
                if (cost < m_ways[i].cost) {
                    m_ways[i].cost = cost;
                    m_ways[i].next = best;
                }
            }
        }
    }

    [[nodiscard]] float echo_of(std::uint32_t room) const {
        return room == k_outside ? 0.0f : std::clamp(m_rooms[room].echo, 0.0f, 1.0f);
    }

    [[nodiscard]] Heard hear(Vec3 listener, std::uint32_t here, Vec3 source, Walls& walls) const {
        const std::uint32_t there = room_at(source);
        const float straight = core::length(source - listener);
        const float apart = std::clamp(straight / k_far, 0.0f, 1.0f);
        if (here == there) {
            const bool clear = walls.clear(listener, source);
            return {.position = source,
                    .volume = clear ? 1.0f : m_settings.behind,
                    .low_pass = clear ? k_clear : k_behind,
                    .echo = echo_of(here) * (0.5f + 0.5f * apart)};
        }
        // A sound from elsewhere has echoed there, and does so again here.
        const float echo = std::max(echo_of(here), echo_of(there));
        const Heard wall{.position = source,
                         .volume = m_settings.wall,
                         .low_pass = m_settings.muffled,
                         .echo = echo * 0.5f};

        std::size_t first = k_none;
        float best = std::numeric_limits<float>::infinity();
        for (std::size_t i = 0; i < m_openings.size(); ++i) {
            if (!touches(m_openings[i], there)) {
                continue;
            }
            const float cost = m_ways[i].cost + core::length(middle(m_openings[i].bounds) - source);
            if (cost < best) {
                best = cost;
                first = i;
            }
        }
        if (first == k_none) {
            return wall;
        }

        // Along the way, tight around each corner.
        Heard way{.volume = 1.0f, .low_pass = k_clear, .echo = echo};
        Vec3 last = source;
        Vec3 heading;
        float length = 0.0f;
        for (std::size_t i = first; i != k_none; i = m_ways[i].next) {
            const std::size_t next = m_ways[i].next;
            const Vec3 toward = next == k_none ? listener : middle(m_openings[next].bounds);
            const Vec3 at = through(m_openings[i].bounds, last, toward);
            const float open = std::clamp(m_openings[i].open, 0.0f, 1.0f);
            way.volume *= m_settings.door + (1.0f - m_settings.door) * open;
            way.low_pass = std::min(way.low_pass, between(m_settings.muffled, k_clear, open));
            const float step = core::length(at - last);
            turn(way, heading, at - last, step);
            length += step;
            last = at;
        }
        const Vec3 rest = last - listener;
        const float step = core::length(rest);
        turn(way, heading, -rest, step);
        length += step;
        // In a doorway, it is heard from where it is.
        way.position = step > 0.3f ? listener + rest * (length / step) : source;

        // Whichever is louder, with how far each is.
        const float by_way = way.volume / std::max(length, 1.0f);
        const float by_wall = wall.volume / std::max(straight, 1.0f);
        return by_way >= by_wall ? way : wall;
    }

    // The more a way turns, the less of the high tones follows.
    static void turn(Heard& way, Vec3& heading, Vec3 step, float length) {
        if (length < 1e-3f) {
            return;
        }
        const Vec3 now = step / length;
        if (core::dot(heading, heading) > 0.5f) {
            // From 0, straight on, to 1, at a right angle and beyond.
            const float bend = 1.0f - std::clamp(core::dot(heading, now), 0.0f, 1.0f);
            way.volume *= 1.0f - (1.0f - k_corner) * bend;
            way.low_pass = std::min(way.low_pass, between(k_around, k_clear, 1.0f - bend));
        }
        heading = now;
    }

    Settings m_settings;
    std::vector<Room> m_rooms;
    std::vector<Opening> m_openings;
    std::vector<Way> m_ways;
    std::unordered_map<std::uint64_t, Known> m_last;
    Echo m_echo;
    bool m_first = true;
};

core::Result<std::unique_ptr<Acoustics>> create(const core::Config& config) {
    Settings settings;
    const std::pair<const char*, float*> all[] = {{"wall", &settings.wall},
                                                  {"door", &settings.door},
                                                  {"behind", &settings.behind},
                                                  {"muffled", &settings.muffled}};
    for (const auto& [name, into] : all) {
        const std::string key = std::format("acoustics.rooms.{}", name);
        if (!config.contains(key)) {
            continue;
        }
        const bool tone = into == &settings.muffled;
        const double least = tone ? 20.0 : 0.0;
        const double most = tone ? 18000.0 : 1.0;
        const auto value = config.get_float(key);
        if (!value.has_value() || !(*value >= least && *value <= most)) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Setting '{}' must be a number from {} to {}", key, least, most)};
        }
        *into = static_cast<float>(*value);
    }
    return std::unique_ptr<Acoustics>{std::make_unique<RoomsAcoustics>(settings)};
}

} // namespace

[[nodiscard]] core::Result<void> register_acoustics_rooms(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Acoustics>{.name = "rooms", .create = &create});
}

} // namespace dream::modules
