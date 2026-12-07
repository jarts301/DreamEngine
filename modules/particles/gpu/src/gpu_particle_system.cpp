// The 'gpu' particle module (ADR 0066): moves particles with compute shaders, for effects of tens
// of thousands. The CPU only keeps count, as each update gives it time: how many particles are
// owed and which slots of the emitter's ring they take. When the frame is drawn, record()
// dispatches particles_simulate_compute.slang over every slot, which gives off the newborn, moves
// the living and writes each slot's instance, and the renderer draws them from that buffer.
//
// It behaves as the 'cpu' module does (ADR 0038, 0054, 0055), with these differences: particles
// are drawn in their slots' order, not sorted; at max_particles the newest take the oldest's
// slots, where the CPU module gives off none; and the same seed gives particles of their own, not
// the CPU module's. Trails are kept in a buffer of their own, for the renderer to build from.

#include "dream/core/handle.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/particles/particles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
namespace {

using core::Mat4;
using core::Vec3;
using core::Vec4;
using namespace particles;

constexpr std::uint32_t k_max_particles_per_emitter = 65536;
// The longest step one dispatch takes; longer ones, such as a warm-up's, are taken in pieces.
constexpr float k_longest_step = 0.05f;
// The most pieces one record takes.
constexpr std::uint32_t k_most_steps = 400;
// particles_simulate_compute.slang's threads in a group.
constexpr std::uint32_t k_group_size = 64;
// How much longer than its emitter's longest lifetime a particle is taken to live, for the GPU's
// sum of steps, which rounds differently from the emitter's clock (ADR 0079).
constexpr double k_lifetime_margin = 0.001;
// Elements of state and of instance for each slot, and of settings for each emitter.
constexpr std::uint32_t k_state_elements = 3;
constexpr std::uint32_t k_instance_elements = 4;
constexpr std::uint32_t k_settings_elements = 31;
constexpr std::uint32_t k_color_curve = 10;
constexpr std::uint32_t k_alpha_curve = 18;
constexpr std::uint32_t k_size_curve = 22;
constexpr std::uint32_t k_speed_curve = 26;
constexpr std::uint32_t k_trail_settings = 30;
// The trail buffer's emitter transform, before the slots' trails; and each slot's elements before
// its ring of points.
constexpr std::uint32_t k_trail_start = 4;
constexpr std::uint32_t k_trail_header = 3;
// The most points one particle's trail keeps, as with the CPU module.
constexpr std::uint32_t k_max_trail_points = 32;

// What particles_simulate_compute.slang reads for one dispatch.
struct Uniforms {
    Mat4 transform;
    Vec4 timing;
    std::array<std::uint32_t, 4> counts{};
    std::array<std::uint32_t, 4> flags{};
};

template <typename To, typename From> core::Handle<To> retag(core::Handle<From> handle) {
    return core::Handle<To>{.index = handle.index, .generation = handle.generation};
}

core::Error invalid(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

bool finite(float value) {
    return std::isfinite(value);
}

// Particles owed all at once, such as a burst: how many, and when within the time the next record
// moves on by, from its start.
// Particles given off at once, `at` that long into the time the next record moves on by, from where
// `transform` placed the emitter then.
struct Burst {
    float at = 0.0f;
    std::uint32_t count = 0;
    Mat4 transform;
};

// `count` particles given off by a record that ended at `time` on the emitter's clock.
struct Birth {
    double time = 0.0;
    std::uint32_t count = 0;
};

bool same_place(const Mat4& a, const Mat4& b) {
    return std::memcmp(&a, &b, sizeof(Mat4)) == 0;
}

struct Emitter {
    EmitterDesc desc;
    rhi::BufferHandle state;
    rhi::BufferHandle instances;
    rhi::BufferHandle settings;
    // Only with trail_seconds.
    rhi::BufferHandle trails;
    Mat4 transform;
    // The cycle, as the CPU module keeps it.
    float cycle_time = 0.0f;
    float owed = 0.0f;
    bool started = false;
    bool ended = false;
    // What the next record does: the time to move on by, the newborn spread over that time and
    // those born at once, each at its moment within it, and whether every slot is emptied first.
    float pending_step = 0.0f;
    std::uint32_t pending_spread = 0;
    std::vector<Burst> pending_bursts;
    bool pending_reset = true;
    // The slot the next newborn takes, and how many have been born, for their random values.
    std::uint32_t next_slot = 0;
    std::uint32_t born = 0;
    // Since the last birth, for knowing when the last particle has died.
    float since_birth = 0.0f;
    // The time every record has moved on by, and the births of the longest lifetime before it,
    // newest last, for the run of slots that may hold living particles (ADR 0079). Slots are
    // taken in turn, so those born since are the slots before next_slot.
    double clock = 0.0;
    std::deque<Birth> births;
};

// The emitter's settings, as particles_simulate_compute.slang reads them.
std::vector<Vec4> settings_of(const EmitterDesc& desc) {
    std::vector<Vec4> out(k_settings_elements);
    const std::uint32_t frames =
        desc.frame_count > 0 ? desc.frame_count : desc.frame_columns * desc.frame_rows;
    out[0] = Vec4{desc.gravity.x, desc.gravity.y, desc.gravity.z, desc.drag};
    out[1] = desc.start_color;
    out[2] = desc.end_color;
    out[3] = Vec4{desc.extents.x, desc.extents.y, desc.extents.z, desc.cone_angle};
    out[4] = Vec4{desc.lifetime.min, desc.lifetime.max, desc.speed.min, desc.speed.max};
    out[5] = Vec4{desc.size.min, desc.size.max, desc.rotation.min, desc.rotation.max};
    out[6] = Vec4{desc.spin.min, desc.spin.max, desc.end_size, desc.local_space ? 1.0f : 0.0f};
    out[7] = Vec4{static_cast<float>(desc.frame_columns), static_cast<float>(desc.frame_rows),
                  static_cast<float>(frames), desc.frame_rate};
    out[8] = Vec4{desc.random_start_frame ? 1.0f : 0.0f, static_cast<float>(desc.shape),
                  static_cast<float>(desc.color_over_life.count),
                  static_cast<float>(desc.alpha_over_life.count)};
    out[9] = Vec4{static_cast<float>(desc.size_over_life.count),
                  static_cast<float>(desc.speed_over_life.count), 0.0f, 0.0f};
    for (std::uint32_t key = 0; key < desc.color_over_life.count; ++key) {
        const ColorKey& color = desc.color_over_life.keys[key];
        out[k_color_curve + key] = Vec4{color.time, color.value.x, color.value.y, color.value.z};
    }
    // Single values, two keys to an element.
    const auto pairs = [&](const Curve& curve, std::uint32_t first) {
        for (std::uint32_t key = 0; key < curve.count; ++key) {
            Vec4& element = out[first + key / 2];
            if (key % 2 == 0) {
                element.x = curve.keys[key].time;
                element.y = curve.keys[key].value;
            } else {
                element.z = curve.keys[key].time;
                element.w = curve.keys[key].value;
            }
        }
    };
    pairs(desc.alpha_over_life, k_alpha_curve);
    pairs(desc.size_over_life, k_size_curve);
    pairs(desc.speed_over_life, k_speed_curve);
    if (desc.trail_seconds > 0.0f) {
        out[k_trail_settings] =
            Vec4{static_cast<float>(desc.trail_points),
                 desc.trail_seconds / static_cast<float>(desc.trail_points), desc.trail_width, 0.0f};
    }
    return out;
}

core::Result<void> check(const EmitterDesc& desc) {
    const auto range_ok = [](Range range) {
        return finite(range.min) && finite(range.max) && range.min <= range.max;
    };
    if (!finite(desc.rate) || desc.rate < 0.0f || !finite(desc.duration) || desc.duration < 0.0f) {
        return invalid("A particle emitter's rate and duration must be 0 or more");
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
    const std::uint64_t grid = std::uint64_t{desc.frame_columns} * desc.frame_rows;
    if (desc.frame_columns == 0 || desc.frame_rows == 0 || grid > 4096 ||
        desc.frame_count > grid) {
        return invalid("A particle emitter's flipbook has 1 to 4096 frames in its grid, and uses "
                       "no more than it has");
    }
    for (const std::uint32_t count : {desc.color_over_life.count, desc.alpha_over_life.count,
                                      desc.size_over_life.count, desc.speed_over_life.count}) {
        if (count > k_max_curve_keys) {
            return invalid(std::format("A particle emitter's curves have at most {} keys",
                                       k_max_curve_keys));
        }
    }
    if (!finite(desc.trail_seconds) || desc.trail_seconds < 0.0f || !finite(desc.trail_width) ||
        desc.trail_width < 0.0f || desc.trail_points < 2 ||
        desc.trail_points > k_max_trail_points) {
        return invalid(std::format("A particle emitter's trail lasts 0 seconds or more, with 2 to "
                                   "{} points and a width of 0 or more",
                                   k_max_trail_points));
    }
    return {};
}

class GpuParticleSystem final : public ParticleSystem {
public:
    ~GpuParticleSystem() override {
        if (m_device == nullptr) {
            return;
        }
        m_emitters.for_each([this](core::Handle<Emitter> /*handle*/, const Emitter& emitter) {
            release(emitter);
        });
        m_device->destroy_pipeline(m_simulate);
        m_device->destroy_shader(m_shader);
    }

    core::Result<void> attach(rhi::Device& device, const FileReader& read_file) override {
        if (!device.supports_compute()) {
            return invalid("The 'gpu' particle module needs a graphics device that runs compute "
                           "shaders");
        }
        // The renderer reads trails' points in its vertex shader. Particles alone don't need it, as
        // they're read as instances (ADR 0080), but there the 'cpu' module draws both.
        if (!device.supports_vertex_storage()) {
            return invalid("The 'gpu' particle module needs a graphics device whose vertex "
                           "shaders read storage buffers, which some OpenGL ES drivers' don't");
        }
        const std::string path = std::format("assets:/shaders/particles_simulate_compute.comp{}",
                                             device.shader_file_suffix());
        core::Result<std::vector<std::byte>> code = read_file(path);
        if (!code.has_value()) {
            return core::Error{code.error().code,
                               std::format("The 'gpu' particle module's shader: {}",
                                           code.error().message)};
        }
        core::Result<rhi::ShaderHandle> shader =
            device.create_shader(rhi::ShaderStage::Compute, code.value());
        if (!shader.has_value()) {
            return shader.error();
        }
        core::Result<rhi::PipelineHandle> pipeline =
            device.create_compute_pipeline(shader.value());
        if (!pipeline.has_value()) {
            device.destroy_shader(shader.value());
            return pipeline.error();
        }
        m_device = &device;
        m_shader = shader.value();
        m_simulate = pipeline.value();
        return {};
    }

    bool on_gpu() const override {
        return true;
    }

    core::Result<EmitterHandle> create_emitter(const EmitterDesc& desc) override {
        if (m_device == nullptr) {
            return invalid("The 'gpu' particle module needs a graphics device to make emitters");
        }
        if (core::Result<void> valid = check(desc); !valid.has_value()) {
            return valid.error();
        }
        Emitter emitter{.desc = desc};
        // Every slot starts empty: a lifetime of 0.
        const std::vector<std::byte> empty_state(std::size_t{desc.max_particles} *
                                                 k_state_elements * rhi::k_storage_element_size);
        const std::vector<std::byte> empty_instances(
            std::size_t{desc.max_particles} * k_instance_elements * rhi::k_storage_element_size);
        const std::vector<Vec4> settings = settings_of(desc);
        core::Result<rhi::BufferHandle> state =
            m_device->create_buffer(rhi::BufferUsage::Storage, empty_state);
        core::Result<rhi::BufferHandle> instances =
            m_device->create_buffer(rhi::BufferUsage::Storage, empty_instances);
        core::Result<rhi::BufferHandle> settings_buffer =
            m_device->create_buffer(rhi::BufferUsage::Storage, std::as_bytes(std::span(settings)));
        if (state.has_value()) {
            emitter.state = state.value();
        }
        if (instances.has_value()) {
            emitter.instances = instances.value();
        }
        if (settings_buffer.has_value()) {
            emitter.settings = settings_buffer.value();
        }
        for (const auto* made : {&state, &instances, &settings_buffer}) {
            if (!made->has_value()) {
                release(emitter);
                return made->error();
            }
        }
        if (desc.trail_seconds > 0.0f) {
            // Every trail starts with no points.
            const std::vector<std::byte> empty_trails(
                (k_trail_start + std::size_t{desc.max_particles} *
                                     (k_trail_header + desc.trail_points)) *
                rhi::k_storage_element_size);
            core::Result<rhi::BufferHandle> trails =
                m_device->create_buffer(rhi::BufferUsage::Storage, empty_trails);
            if (!trails.has_value()) {
                release(emitter);
                return trails.error();
            }
            emitter.trails = trails.value();
        }
        return retag<EmitterTag>(m_emitters.create(std::move(emitter)));
    }

    void destroy_emitter(EmitterHandle handle) override {
        const auto key = retag<Emitter>(handle);
        if (const Emitter* const emitter = m_emitters.get(key)) {
            release(*emitter);
            m_emitters.destroy(key);
        }
    }

    void update(EmitterHandle handle, const Mat4& transform, float seconds,
                bool emitting) override {
        Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        if (emitter == nullptr) {
            return;
        }
        const float step = finite(seconds) ? std::max(seconds, 0.0f) : 0.0f;
        const EmitterDesc& desc = emitter->desc;
        emitter->transform = transform;
        const float start = emitter->pending_step;
        emitter->pending_step += step;
        emitter->since_birth += step;

        // The same cycle as the CPU module's: a burst as each cycle starts, then the rate.
        if (emitting && !emitter->ended) {
            if (!emitter->started) {
                emitter->started = true;
                owe_burst(*emitter, desc.burst, start, transform);
                if (!desc.loop && desc.duration <= 0.0f) {
                    emitter->ended = true;
                }
            }
            if (!emitter->ended) {
                float within = step;
                if (desc.duration > 0.0f && !desc.loop) {
                    within = std::min(step, desc.duration - emitter->cycle_time);
                }
                emitter->owed += desc.rate * std::max(0.0f, within);
                const auto due = static_cast<std::uint32_t>(emitter->owed);
                emitter->owed -= static_cast<float>(due);
                owe_spread(*emitter, due);
                emitter->cycle_time += step;
                if (desc.duration > 0.0f && emitter->cycle_time >= desc.duration) {
                    if (desc.loop) {
                        emitter->cycle_time = std::fmod(emitter->cycle_time, desc.duration);
                        // When the new cycle started, within this step.
                        owe_burst(*emitter, desc.burst,
                                  std::max(start, emitter->pending_step - emitter->cycle_time),
                                  transform);
                    } else {
                        emitter->ended = true;
                    }
                }
            }
        }
    }

    // Each burst is given off from its own place: several in one frame, from an emitter moved
    // between them, as a character's footsteps are, each come from where it was asked for.
    void burst(EmitterHandle handle, const Mat4& transform, std::uint32_t count) override {
        if (Emitter* const emitter = m_emitters.get(retag<Emitter>(handle))) {
            owe_burst(*emitter, count, emitter->pending_step, transform);
        }
    }

    void restart(EmitterHandle handle) override {
        if (Emitter* const emitter = m_emitters.get(retag<Emitter>(handle))) {
            emitter->cycle_time = 0.0f;
            emitter->owed = 0.0f;
            emitter->started = false;
            emitter->ended = false;
            emitter->pending_step = 0.0f;
            emitter->pending_spread = 0;
            emitter->pending_bursts.clear();
            emitter->pending_reset = true;
            emitter->next_slot = 0;
            emitter->born = 0;
            emitter->since_birth = 0.0f;
            emitter->clock = 0.0;
            emitter->births.clear();
        }
    }

    std::span<const Particle> particles(EmitterHandle /*handle*/) const override {
        return {};
    }

    // Trails are only on the GPU too.
    std::span<const Vec3> trail_points(EmitterHandle /*handle*/) const override {
        return {};
    }

    std::span<const std::uint32_t> trail_lengths(EmitterHandle /*handle*/) const override {
        return {};
    }

    // Ended, with nothing owed, and no particle born within the longest lifetime.
    bool finished(EmitterHandle handle) const override {
        const Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        return emitter == nullptr ||
               (emitter->ended && emitter->pending_spread == 0 && emitter->pending_bursts.empty() &&
                emitter->since_birth >= emitter->desc.lifetime.max);
    }

    GpuParticles record(EmitterHandle handle, rhi::CommandList& commands) override {
        Emitter* const emitter = m_emitters.get(retag<Emitter>(handle));
        if (emitter == nullptr || m_device == nullptr) {
            return {};
        }
        // A long time is moved on in pieces, so gravity and drag act as they do over frames, with
        // the newborn shared between the pieces as they were owed over it.
        const float total = emitter->pending_step;
        const std::uint32_t pieces =
            total > k_longest_step
                ? std::min(static_cast<std::uint32_t>(std::ceil(total / k_longest_step)),
                           k_most_steps)
                : 1;
        const std::uint32_t slots = emitter->desc.max_particles;
        // Emptying every slot forgets those born before.
        if (emitter->pending_reset) {
            emitter->births.clear();
        }
        std::uint64_t given = 0;
        commands.bind_storage_buffer(0, emitter->state);
        commands.bind_storage_buffer(1, emitter->instances);
        commands.bind_storage_buffer(2, emitter->settings);
        if (emitter->trails.is_valid()) {
            commands.bind_storage_buffer(3, emitter->trails);
        }
        for (std::uint32_t piece = 0; piece < pieces; ++piece) {
            // Shared evenly between the pieces, as they were owed over the time.
            const std::uint64_t owed = emitter->pending_spread;
            const auto spread =
                static_cast<std::uint32_t>(owed * (piece + 1) / pieces - owed * piece / pieces);
            // Those born at once come with the piece their moment falls in, from where the emitter
            // is then; those from elsewhere are given off after it, each from its own place.
            std::uint32_t now = 0;
            for (const Burst& burst : emitter->pending_bursts) {
                if (piece_of(burst, total, pieces) == piece && !elsewhere(*emitter, burst)) {
                    now += burst.count;
                }
            }
            const std::uint32_t newborn = std::min(spread + now, slots);
            const float step = total / static_cast<float>(pieces);
            Uniforms uniforms{
                .transform = emitter->transform,
                .timing = Vec4{step, step, 0.0f, 0.0f},
                .counts = {slots, emitter->next_slot, newborn, std::min(spread, newborn)},
                .flags = {piece == 0 && emitter->pending_reset ? 1u : 0u, emitter->desc.seed,
                          emitter->born, 0u}};
            commands.set_uniforms(std::as_bytes(std::span(&uniforms, 1)));
            commands.dispatch(m_simulate, {(slots + k_group_size - 1) / k_group_size, 1, 1});
            emitter->next_slot = (emitter->next_slot + newborn) % slots;
            emitter->born += newborn;
            given += newborn;
            for (const Burst& burst : emitter->pending_bursts) {
                if (piece_of(burst, total, pieces) != piece || !elsewhere(*emitter, burst)) {
                    continue;
                }
                // Only born: the living have moved on already, and the newborn are as young as
                // those born with the piece.
                const std::uint32_t born = std::min(burst.count, slots);
                const Uniforms only_born{.transform = burst.transform,
                                         .timing = Vec4{0.0f, 0.0f, 0.0f, 0.0f},
                                         .counts = {slots, emitter->next_slot, born, 0u},
                                         .flags = {0u, emitter->desc.seed, emitter->born, 0u}};
                commands.set_uniforms(std::as_bytes(std::span(&only_born, 1)));
                commands.dispatch(m_simulate, {(slots + k_group_size - 1) / k_group_size, 1, 1});
                emitter->next_slot = (emitter->next_slot + born) % slots;
                emitter->born += born;
                given += born;
            }
        }
        for (std::uint32_t slot = 0; slot < 4; ++slot) {
            commands.bind_storage_buffer(slot, rhi::BufferHandle{});
        }
        emitter->pending_step = 0.0f;
        emitter->pending_spread = 0;
        emitter->pending_bursts.clear();
        emitter->pending_reset = false;

        // Only those born within the longest lifetime may live, in the slots they took last.
        emitter->clock += static_cast<double>(total);
        if (given > 0) {
            emitter->births.push_back(Birth{
                .time = emitter->clock,
                .count = static_cast<std::uint32_t>(std::min<std::uint64_t>(given, slots))});
        }
        const double longest = static_cast<double>(emitter->desc.lifetime.max) + k_lifetime_margin;
        while (!emitter->births.empty() &&
               emitter->clock - emitter->births.front().time >= longest) {
            emitter->births.pop_front();
        }
        std::uint64_t alive = 0;
        for (const Birth& birth : emitter->births) {
            alive += birth.count;
        }
        const auto count = static_cast<std::uint32_t>(std::min<std::uint64_t>(alive, slots));
        return GpuParticles{
            .instances = emitter->instances,
            .count = count,
            .first = (emitter->next_slot + slots - count) % slots,
            .slots = slots,
            .trails = emitter->trails,
            .trail_points = emitter->trails.is_valid() ? emitter->desc.trail_points : 0};
    }

private:
    // Owes `count` newborn to the next record, spread over the time it moves on by.
    static void owe_spread(Emitter& emitter, std::uint32_t count) {
        if (count == 0) {
            return;
        }
        // As many as the longest record's pieces could each take, so a long warm-up gives off as
        // many over its time as frames would, the newest taking the oldest's slots.
        emitter.pending_spread = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(std::uint64_t{emitter.pending_spread} + count,
                                    std::uint64_t{emitter.desc.max_particles} * k_most_steps));
        emitter.since_birth = 0.0f;
    }

    // Which of a record's pieces a burst is given off with.
    static std::uint32_t piece_of(const Burst& burst, float total, std::uint32_t pieces) {
        const auto at = static_cast<std::uint32_t>(std::max(burst.at, 0.0f) /
                                                   std::max(total, 1e-9f) *
                                                   static_cast<float>(pieces));
        return std::min(at, pieces - 1);
    }

    // Whether a burst is given off from somewhere other than where the record's emitter is, and so
    // in a step of its own. Particles in the emitter's space are drawn where it is, so theirs never
    // are.
    static bool elsewhere(const Emitter& emitter, const Burst& burst) {
        return !emitter.desc.local_space && !same_place(burst.transform, emitter.transform);
    }

    // Owes `count` newborn to the next record, all born `at` that long into the time it moves on
    // by, so a burst owed late in a long warm-up is as young as it would have been over frames,
    // from where `transform` places the emitter.
    static void owe_burst(Emitter& emitter, std::uint32_t count, float at, const Mat4& transform) {
        if (count == 0) {
            return;
        }
        count = std::min(count, emitter.desc.max_particles);
        if (!emitter.pending_bursts.empty() && emitter.pending_bursts.back().at == at &&
            same_place(emitter.pending_bursts.back().transform, transform)) {
            Burst& last = emitter.pending_bursts.back();
            last.count = std::min(last.count + count, emitter.desc.max_particles);
        } else {
            emitter.pending_bursts.push_back(Burst{.at = at, .count = count, .transform = transform});
        }
        emitter.since_birth = 0.0f;
    }

    void release(const Emitter& emitter) {
        for (const rhi::BufferHandle buffer :
             {emitter.state, emitter.instances, emitter.settings, emitter.trails}) {
            if (buffer.is_valid()) {
                m_device->destroy_buffer(buffer);
            }
        }
    }

    rhi::Device* m_device = nullptr;
    rhi::ShaderHandle m_shader;
    rhi::PipelineHandle m_simulate;
    core::HandlePool<Emitter> m_emitters;
};

core::Result<std::unique_ptr<ParticleSystem>> create(const core::Config& /*config*/) {
    return std::unique_ptr<ParticleSystem>{std::make_unique<GpuParticleSystem>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_particles_gpu(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<ParticleSystem>{.name = "gpu", .create = &create});
}

} // namespace dream::modules
