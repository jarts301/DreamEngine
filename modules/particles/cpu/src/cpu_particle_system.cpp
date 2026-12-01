// Particles simulated on the CPU (ADR 0038): each emitter keeps its particles in one array, moves
// them on with simple physics every update, and writes them out in world space for the renderer.
// A few thousand particles cost well under a millisecond on a phone.

#include "dream/core/handle.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/module_registry.h"
#include "dream/particles/particles.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using core::Mat4;
using core::Vec3;
using core::Vec4;
using namespace particles;

// More than this many in one emitter is almost always a mistake, and would fill the renderer's
// per-frame memory on its own.
constexpr std::uint32_t k_max_particles_per_emitter = 65536;

// Longer steps are cut to this, so a stall doesn't throw particles far through the world.
constexpr float k_longest_step = 0.25f;

template <typename To, typename From> core::Handle<To> retag(core::Handle<From> handle) {
    return core::Handle<To>{.index = handle.index, .generation = handle.generation};
}

// A small, fast generator (PCG-style), so the same seed always gives the same particles.
class Random {
public:
    explicit Random(std::uint32_t seed) : m_state(seed * 2654435761u + 1u) {}

    // In [0, 1).
    float next() {
        m_state = m_state * 747796405u + 2891336453u;
        std::uint32_t word = ((m_state >> ((m_state >> 28u) + 4u)) ^ m_state) * 277803737u;
        word = (word >> 22u) ^ word;
        return static_cast<float>(word >> 8u) * (1.0f / 16777216.0f);
    }

    float between(Range range) {
        return range.min + (range.max - range.min) * next();
    }

    Vec3 unit_vector() {
        const float z = 2.0f * next() - 1.0f;
        const float angle = core::k_two_pi * next();
        const float across = std::sqrt(std::max(0.0f, 1.0f - z * z));
        return Vec3{across * std::cos(angle), across * std::sin(angle), z};
    }

private:
    std::uint32_t m_state;
};

struct State {
    Vec3 position;
    Vec3 velocity;
    float age = 0.0f;
    float lifetime = 1.0f;
    float size = 0.0f;
    float rotation = 0.0f;
    float spin = 0.0f;
    // Its first frame of the flipbook.
    std::uint32_t start_frame = 0;
    // Its trail (ADR 0057): a ring of points in the emitter's trail store, how many it holds, where
    // the next goes, and the time since the last.
    std::uint32_t trail_count = 0;
    std::uint32_t trail_next = 0;
    float trail_clock = 0.0f;
};

// The most points one particle's trail keeps.
constexpr std::uint32_t k_max_trail_points = 32;

struct Emitter {
    EmitterDesc desc;
    Random random;
    std::vector<State> states;
    std::vector<Particle> drawn;
    // Each particle's trail points, trail_points of room for each, in the order of `states`.
    std::vector<Vec3> trail_store;
    // Written out with `drawn`: every trail, oldest point first, and their lengths.
    std::vector<Vec3> trail_out;
    std::vector<std::uint32_t> trail_lengths;
    float cycle_time = 0.0f;
    // Particles owed by the rate but not born yet: a fraction of one.
    float owed = 0.0f;
    bool started = false;
    bool ended = false;
};

core::Error invalid(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

bool finite(float value) {
    return std::isfinite(value);
}

// Keys at times from 0 to 1, in order, at most k_max_curve_keys of them, whose values `value_ok`
// accepts.
template <typename CurveType, typename Check>
bool curve_ok(const CurveType& curve, Check value_ok) {
    if (curve.count > k_max_curve_keys) {
        return false;
    }
    float last = 0.0f;
    for (std::uint32_t index = 0; index < curve.count; ++index) {
        const auto& key = curve.keys[index];
        if (!finite(key.time) || key.time < last || key.time > 1.0f || !value_ok(key.value)) {
            return false;
        }
        last = key.time;
    }
    return true;
}

bool curve_ok(const Curve& curve) {
    return curve_ok(curve, [](float value) { return finite(value) && value >= 0.0f; });
}

bool curve_ok(const ColorCurve& curve) {
    return curve_ok(curve, [](const Vec3& value) {
        return finite(value.x) && finite(value.y) && finite(value.z) && value.x >= 0.0f &&
               value.y >= 0.0f && value.z >= 0.0f;
    });
}

// A curve's value at `t`, from 0 to 1: its keys' values, with straight lines between them.
template <typename CurveType> auto sample(const CurveType& curve, float t) {
    const auto& keys = curve.keys;
    if (t <= keys[0].time) {
        return keys[0].value;
    }
    for (std::uint32_t index = 1; index < curve.count; ++index) {
        if (t <= keys[index].time) {
            const float span = keys[index].time - keys[index - 1].time;
            const float along = span > 0.0f ? (t - keys[index - 1].time) / span : 1.0f;
            return keys[index - 1].value + (keys[index].value - keys[index - 1].value) * along;
        }
    }
    return keys[curve.count - 1].value;
}

core::Result<void> check(const EmitterDesc& desc) {
    const auto range_ok = [](Range range) {
        return finite(range.min) && finite(range.max) && range.min <= range.max;
    };
    if (!finite(desc.rate) || desc.rate < 0.0f) {
        return invalid("A particle emitter's rate must be 0 or more");
    }
    if (!finite(desc.duration) || desc.duration < 0.0f) {
        return invalid("A particle emitter's duration must be 0 or more");
    }
    if (desc.max_particles == 0 || desc.max_particles > k_max_particles_per_emitter) {
        return invalid(std::format("A particle emitter's max_particles must be from 1 to {}",
                                   k_max_particles_per_emitter));
    }
    if (!range_ok(desc.lifetime) || desc.lifetime.min <= 0.0f) {
        return invalid("A particle emitter's lifetime must be above 0, with its smallest first");
    }
    for (const Range range : {desc.speed, desc.size, desc.rotation, desc.spin}) {
        if (!range_ok(range)) {
            return invalid("A particle emitter's ranges must have their smallest value first");
        }
    }
    if (desc.size.min < 0.0f || !finite(desc.end_size) || desc.end_size < 0.0f) {
        return invalid("A particle emitter's sizes must be 0 or more");
    }
    if (!finite(desc.cone_angle) || desc.cone_angle < 0.0f || desc.cone_angle > core::k_pi) {
        return invalid("A particle emitter's cone angle must be from 0 to pi radians");
    }
    if (!finite(desc.drag) || desc.drag < 0.0f) {
        return invalid("A particle emitter's drag must be 0 or more");
    }
    for (const float extent : {desc.extents.x, desc.extents.y, desc.extents.z}) {
        if (!finite(extent) || extent < 0.0f) {
            return invalid("A particle emitter's extents must be 0 or more");
        }
    }
    const std::uint64_t grid = std::uint64_t{desc.frame_columns} * desc.frame_rows;
    if (desc.frame_columns == 0 || desc.frame_rows == 0 || grid > 4096 ||
        desc.frame_count > grid) {
        return invalid("A particle emitter's flipbook has 1 to 4096 frames in its grid, and uses "
                       "no more than it has");
    }
    if (!finite(desc.trail_seconds) || desc.trail_seconds < 0.0f || !finite(desc.trail_width) ||
        desc.trail_width < 0.0f || desc.trail_points < 2 ||
        desc.trail_points > k_max_trail_points) {
        return invalid(std::format("A particle emitter's trail lasts 0 seconds or more, with 2 to "
                                   "{} points, and a width of 0 or more",
                                   k_max_trail_points));
    }
    if (!finite(desc.frame_rate) || desc.frame_rate < 0.0f) {
        return invalid("A particle emitter's frame_rate must be 0 or more");
    }
    if (!curve_ok(desc.color_over_life) || !curve_ok(desc.alpha_over_life) ||
        !curve_ok(desc.size_over_life) || !curve_ok(desc.speed_over_life)) {
        return invalid(std::format("A particle emitter's curves have at most {} keys, at times "
                                   "from 0 to 1 in order, with values of 0 or more",
                                   k_max_curve_keys));
    }
    return {};
}

// The flipbook frames an emitter uses.
std::uint32_t frame_count(const EmitterDesc& desc) {
    return desc.frame_count > 0 ? desc.frame_count : desc.frame_columns * desc.frame_rows;
}

// Gives off `count` particles, the k-th of them `ages[k]` seconds old already, so particles born
// during a long frame spread out along their way instead of starting in a clump.
void emit(Emitter& emitter, const Mat4& transform, std::uint32_t count, float step) {
    const EmitterDesc& desc = emitter.desc;
    const std::size_t room = desc.max_particles - std::min<std::size_t>(desc.max_particles,
                                                                         emitter.states.size());
    const std::uint32_t born = static_cast<std::uint32_t>(std::min<std::size_t>(count, room));
    Random& random = emitter.random;
    for (std::uint32_t index = 0; index < born; ++index) {
        Vec3 position{};
        Vec3 direction{0.0f, 1.0f, 0.0f};
        switch (desc.shape) {
        case EmitterShape::Point:
            direction = random.unit_vector();
            break;
        case EmitterShape::Sphere: {
            direction = random.unit_vector();
            position = direction * (desc.extents.x * std::cbrt(random.next()));
            break;
        }
        case EmitterShape::Box:
            position = Vec3{(2.0f * random.next() - 1.0f) * desc.extents.x,
                            (2.0f * random.next() - 1.0f) * desc.extents.y,
                            (2.0f * random.next() - 1.0f) * desc.extents.z};
            direction = random.unit_vector();
            break;
        case EmitterShape::Cone: {
            const float radius = desc.extents.x * std::sqrt(random.next());
            const float around = core::k_two_pi * random.next();
            position = Vec3{radius * std::cos(around), 0.0f, radius * std::sin(around)};
            // Even over the cone's cap of directions.
            const float cos_angle = 1.0f - random.next() * (1.0f - std::cos(desc.cone_angle));
            const float sin_angle = std::sqrt(std::max(0.0f, 1.0f - cos_angle * cos_angle));
            const float turn = core::k_two_pi * random.next();
            direction = Vec3{sin_angle * std::cos(turn), cos_angle, sin_angle * std::sin(turn)};
            break;
        }
        }
        Vec3 velocity = direction * random.between(desc.speed);
        if (!desc.local_space) {
            position = core::transform_point(transform, position);
            velocity = core::transform_direction(transform, velocity);
        }
        State state{.position = position,
                    .velocity = velocity,
                    .age = 0.0f,
                    .lifetime = random.between(desc.lifetime),
                    .size = random.between(desc.size),
                    .rotation = random.between(desc.rotation),
                    .spin = random.between(desc.spin)};
        // Drawn after the rest, so effects without a flipbook keep the particles they had.
        if (desc.random_start_frame) {
            const std::uint32_t frames = frame_count(desc);
            state.start_frame = std::min(
                static_cast<std::uint32_t>(random.next() * static_cast<float>(frames)), frames - 1);
        }
        if (step > 0.0f && born > 1) {
            const float age = step * (static_cast<float>(born - 1 - index) + 0.5f) /
                              static_cast<float>(born);
            state.age = age;
            state.position = state.position + state.velocity * age;
            state.rotation += state.spin * age;
        }
        emitter.states.push_back(state);
        if (desc.trail_seconds > 0.0f) {
            emitter.trail_store.resize(emitter.states.size() * desc.trail_points);
        }
    }
}

// A particle's frame: at the emitter's rate, looping, or once over its life without one.
std::uint32_t frame_of(const EmitterDesc& desc, const State& state, float t) {
    const std::uint32_t frames = frame_count(desc);
    if (frames <= 1) {
        return 0;
    }
    const auto played = desc.frame_rate > 0.0f
                            ? static_cast<std::uint64_t>(state.age * desc.frame_rate)
                            : std::min<std::uint64_t>(
                                  static_cast<std::uint64_t>(t * static_cast<float>(frames)),
                                  frames - 1);
    return static_cast<std::uint32_t>((state.start_frame + played) % frames);
}

void write_drawn(Emitter& emitter, const Mat4& transform) {
    const EmitterDesc& desc = emitter.desc;
    emitter.drawn.clear();
    emitter.drawn.reserve(emitter.states.size());
    for (const State& state : emitter.states) {
        const float t = std::clamp(state.age / state.lifetime, 0.0f, 1.0f);
        // The even change from start to end, unless a curve gives the value over its life.
        Vec4 color = core::lerp(desc.start_color, desc.end_color, t);
        if (desc.color_over_life.count > 0) {
            const Vec3 rgb = sample(desc.color_over_life, t);
            color = Vec4{rgb.x, rgb.y, rgb.z, color.w};
        }
        if (desc.alpha_over_life.count > 0) {
            color.w = sample(desc.alpha_over_life, t);
        }
        const float grown = desc.size_over_life.count > 0 ? sample(desc.size_over_life, t)
                                                          : 1.0f + (desc.end_size - 1.0f) * t;
        emitter.drawn.push_back(Particle{
            .position = desc.local_space ? core::transform_point(transform, state.position)
                                         : state.position,
            .size = state.size * grown,
            .color = color,
            .rotation = state.rotation,
            .frame = frame_of(desc, state, t),
        });
    }

    // Each particle's trail, oldest point first, in the world.
    emitter.trail_out.clear();
    emitter.trail_lengths.clear();
    if (desc.trail_seconds <= 0.0f) {
        return;
    }
    const std::uint32_t stride = desc.trail_points;
    for (std::size_t index = 0; index < emitter.states.size(); ++index) {
        const State& state = emitter.states[index];
        const std::size_t base = index * stride;
        // The oldest is where the next would go once the ring is full, and the first otherwise.
        const std::uint32_t oldest = state.trail_count == stride ? state.trail_next : 0;
        for (std::uint32_t step = 0; step < state.trail_count; ++step) {
            const Vec3 point = emitter.trail_store[base + (oldest + step) % stride];
            emitter.trail_out.push_back(desc.local_space ? core::transform_point(transform, point)
                                                         : point);
        }
        emitter.trail_lengths.push_back(state.trail_count);
    }
}

class CpuParticleSystem final : public ParticleSystem {
public:
    core::Result<EmitterHandle> create_emitter(const EmitterDesc& desc) override {
        if (core::Result<void> valid = check(desc); !valid.has_value()) {
            return valid.error();
        }
        return retag<EmitterTag>(
            m_emitters.create(Emitter{.desc = desc, .random = Random(desc.seed)}));
    }

    void destroy_emitter(EmitterHandle emitter) override {
        m_emitters.destroy(retag<Emitter>(emitter));
    }

    void update(EmitterHandle handle, const Mat4& transform, float seconds,
                bool emitting) override {
        Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        if (emitter == nullptr) {
            return;
        }
        const float step = finite(seconds) ? std::clamp(seconds, 0.0f, k_longest_step) : 0.0f;
        const EmitterDesc& desc = emitter->desc;

        // The living move on, and the dead go, keeping the order of the rest.
        const float keep = std::exp(-desc.drag * step);
        // The living move on, and the dead go, keeping the order of the rest and their trails.
        const bool trails = desc.trail_seconds > 0.0f;
        const std::uint32_t stride = desc.trail_points;
        const float spacing = desc.trail_seconds / static_cast<float>(stride);
        const auto trail_of = [&](std::size_t index) {
            return emitter->trail_store.begin() + static_cast<std::ptrdiff_t>(index * stride);
        };
        std::size_t kept = 0;
        for (std::size_t index = 0; index < emitter->states.size(); ++index) {
            State& state = emitter->states[index];
            state.age += step;
            if (state.age >= state.lifetime) {
                continue;
            }
            // Where it was, every `spacing` seconds, before it moves on.
            if (trails) {
                state.trail_clock += step;
                if (state.trail_clock >= spacing) {
                    state.trail_clock = std::fmod(state.trail_clock, spacing);
                    *(trail_of(index) + state.trail_next) = state.position;
                    state.trail_next = (state.trail_next + 1) % stride;
                    state.trail_count = std::min(state.trail_count + 1, stride);
                }
            }
            state.velocity = (state.velocity + desc.gravity * step) * keep;
            // Faster or slower over its life, when a curve says so.
            const float pace = desc.speed_over_life.count > 0
                                   ? sample(desc.speed_over_life,
                                            std::min(state.age / state.lifetime, 1.0f))
                                   : 1.0f;
            state.position = state.position + state.velocity * (pace * step);
            state.rotation += state.spin * step;
            if (kept != index) {
                emitter->states[kept] = state;
                if (trails) {
                    std::copy_n(trail_of(index), stride, trail_of(kept));
                }
            }
            ++kept;
        }
        emitter->states.resize(kept);
        if (trails) {
            emitter->trail_store.resize(kept * stride);
        }

        if (emitting && !emitter->ended) {
            if (!emitter->started) {
                emitter->started = true;
                emit(*emitter, transform, desc.burst, 0.0f);
                if (!desc.loop && desc.duration <= 0.0f) {
                    emitter->ended = true;
                }
            }
            if (!emitter->ended) {
                // The rate's particles for this step, then the cycle's end, if it comes.
                float within = step;
                if (desc.duration > 0.0f && !desc.loop) {
                    within = std::min(step, desc.duration - emitter->cycle_time);
                }
                emitter->owed += desc.rate * std::max(0.0f, within);
                const auto due = static_cast<std::uint32_t>(emitter->owed);
                emitter->owed -= static_cast<float>(due);
                emit(*emitter, transform, due, within);
                emitter->cycle_time += step;
                if (desc.duration > 0.0f && emitter->cycle_time >= desc.duration) {
                    if (desc.loop) {
                        emitter->cycle_time = std::fmod(emitter->cycle_time, desc.duration);
                        emit(*emitter, transform, desc.burst, 0.0f);
                    } else {
                        emitter->ended = true;
                    }
                }
            }
        }
        write_drawn(*emitter, transform);
    }

    void burst(EmitterHandle handle, const Mat4& transform, std::uint32_t count) override {
        if (Emitter* const emitter = m_emitters.get(retag<Emitter>(handle))) {
            emit(*emitter, transform, count, 0.0f);
            write_drawn(*emitter, transform);
        }
    }

    void restart(EmitterHandle handle) override {
        if (Emitter* const emitter = m_emitters.get(retag<Emitter>(handle))) {
            emitter->states.clear();
            emitter->drawn.clear();
            emitter->trail_store.clear();
            emitter->trail_out.clear();
            emitter->trail_lengths.clear();
            emitter->random = Random(emitter->desc.seed);
            emitter->cycle_time = 0.0f;
            emitter->owed = 0.0f;
            emitter->started = false;
            emitter->ended = false;
        }
    }

    std::span<const Particle> particles(EmitterHandle handle) const override {
        const Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        return emitter != nullptr ? std::span<const Particle>(emitter->drawn)
                                  : std::span<const Particle>{};
    }

    std::span<const Vec3> trail_points(EmitterHandle handle) const override {
        const Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        return emitter != nullptr ? std::span<const Vec3>(emitter->trail_out)
                                  : std::span<const Vec3>{};
    }

    std::span<const std::uint32_t> trail_lengths(EmitterHandle handle) const override {
        const Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        return emitter != nullptr ? std::span<const std::uint32_t>(emitter->trail_lengths)
                                  : std::span<const std::uint32_t>{};
    }

    bool finished(EmitterHandle handle) const override {
        const Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        return emitter == nullptr || (emitter->ended && emitter->states.empty());
    }

private:
    core::HandlePool<Emitter> m_emitters;
};

core::Result<std::unique_ptr<ParticleSystem>> create(const core::Config& /*config*/) {
    return std::unique_ptr<ParticleSystem>{std::make_unique<CpuParticleSystem>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_particles_cpu(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<ParticleSystem>{.name = "cpu", .create = &create});
}

} // namespace dream::modules
