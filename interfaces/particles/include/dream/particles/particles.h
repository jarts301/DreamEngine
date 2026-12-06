#pragma once

#include "dream/core/handle.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/rhi/rhi.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

namespace dream::particles {

// Simulates particle effects (ADR 0038): emitters that give off many small, short-lived particles,
// such as fire, smoke, sparks, dust and magic. A module moves each emitter's particles on every
// frame and gives them back in world space; the runtime hands them to the renderer, which draws
// each as a quad facing the camera.

// A value chosen at random between min and max, for each particle as it is born.
struct Range {
    float min = 0.0f;
    float max = 0.0f;

    constexpr bool operator==(const Range&) const = default;
};

// A value over a particle's life (ADR 0054): keys at times from 0, as it is born, to 1, as it dies,
// in order, with straight lines between them. Before the first key its value holds, and after the
// last. With no keys, the curve isn't used, and the settings it would replace apply.
inline constexpr std::size_t k_max_curve_keys = 8;

struct CurveKey {
    float time = 0.0f;
    float value = 0.0f;

    constexpr bool operator==(const CurveKey&) const = default;
};

struct Curve {
    std::array<CurveKey, k_max_curve_keys> keys{};
    std::uint32_t count = 0;

    constexpr bool operator==(const Curve&) const = default;
};

// The same for a linear color, red, green and blue.
struct ColorKey {
    float time = 0.0f;
    core::Vec3 value;

    constexpr bool operator==(const ColorKey&) const = default;
};

struct ColorCurve {
    std::array<ColorKey, k_max_curve_keys> keys{};
    std::uint32_t count = 0;

    constexpr bool operator==(const ColorCurve&) const = default;
};

// Where in the emitter's space particles are born, and which way they leave.
enum class EmitterShape : std::uint8_t {
    // At the emitter's origin, leaving every way.
    Point,
    // Inside a sphere of radius `extents.x`, leaving away from its middle.
    Sphere,
    // Inside a box of half-size `extents`, leaving every way.
    Box,
    // On a disc of radius `extents.x` across the emitter's XZ plane, leaving up its +Y axis within
    // `cone_angle` of it: fountains, fire and smoke.
    Cone,
};

// How one emitter behaves. Every distance is in meters and every time in seconds.
struct EmitterDesc {
    // How many particles are born per second while the emitter is emitting.
    float rate = 10.0f;
    // How many are born at once when the emitter starts, and again each time it loops.
    std::uint32_t burst = 0;
    // How long one cycle lasts: 0 emits for as long as the emitter lives.
    float duration = 0.0f;
    // At the end of a cycle, start another; otherwise stop emitting, and finish once the last
    // particle has died. With a duration of 0, an emitter that doesn't loop gives off only its
    // burst: a one-off such as an explosion.
    bool loop = true;
    // The most particles alive at once. None are born while there are this many.
    std::uint32_t max_particles = 256;

    EmitterShape shape = EmitterShape::Point;
    core::Vec3 extents{0.0f, 0.0f, 0.0f};
    // For Cone: how far from the +Y axis particles may leave, in radians.
    float cone_angle = 0.4f;

    Range lifetime{1.0f, 1.0f};
    // Meters per second as a particle is born, the way its shape sends it.
    Range speed{1.0f, 1.0f};
    // Across, in meters, as a particle is born.
    Range size{0.1f, 0.1f};
    // How much a particle's size is multiplied by when it dies, changing evenly over its life.
    float end_size = 1.0f;
    // In radians around the view direction, as a particle is born, and how fast it turns.
    Range rotation{0.0f, 0.0f};
    Range spin{0.0f, 0.0f};
    // Linear color and opacity as a particle is born and as it dies, mixed evenly in between.
    // Colors may go above 1 for glowing effects in HDR.
    core::Vec4 start_color{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 end_color{1.0f, 1.0f, 1.0f, 0.0f};

    // Over a particle's life, in place of the even change above, when they have keys: its color,
    // in place of start_color's and end_color's red, green and blue; its opacity, in place of
    // their alpha; its size, as a multiple of its size at birth, in place of end_size; and its
    // speed, as a multiple of how fast it moves, as a spark slowing to a drift.
    ColorCurve color_over_life;
    Curve alpha_over_life;
    Curve size_over_life;
    Curve speed_over_life;

    // The texture as a grid of equal frames, numbered from the top left, row by row: a flipbook,
    // such as a flame drawn in frames (ADR 0055). frame_count frames are used, all of them with 0.
    // With a frame_rate, each particle plays them at that many a second, looping; without one,
    // once over its life. random_start_frame starts each particle at a frame of its own, so
    // neighbors don't flicker in step.
    std::uint32_t frame_columns = 1;
    std::uint32_t frame_rows = 1;
    std::uint32_t frame_count = 0;
    float frame_rate = 0.0f;
    bool random_start_frame = false;

    // A trail behind each particle (ADR 0057): where it was over the last trail_seconds, kept as
    // up to trail_points points, evenly spaced in time. 0 seconds leaves none. trail_width is how
    // wide it is drawn, at the particle; 0 takes the particle's size.
    float trail_seconds = 0.0f;
    std::uint32_t trail_points = 8;
    float trail_width = 0.0f;

    // Acceleration in world space, such as {0, -9.8, 0} for falling sparks, or upward for smoke.
    core::Vec3 gravity{0.0f, 0.0f, 0.0f};
    // How quickly particles slow down: each second their speed is multiplied by exp(-drag).
    float drag = 0.0f;
    // Particles move with the emitter, as a jet's exhaust; otherwise they stay where they were
    // born in the world, as a trail of smoke.
    bool local_space = false;
    // The same seed gives the same particles for the same updates, for screenshot checks.
    std::uint32_t seed = 1;

    bool operator==(const EmitterDesc&) const = default;
};

// One live particle, as the renderer draws it.
struct Particle {
    // In world space.
    core::Vec3 position;
    // Across, in meters.
    float size = 0.0f;
    // Linear, with its opacity in w.
    core::Vec4 color;
    // In radians around the view direction.
    float rotation = 0.0f;
    // Its frame of the emitter's flipbook, from 0.
    std::uint32_t frame = 0;
};

struct EmitterTag;
using EmitterHandle = core::Handle<EmitterTag>;

// Reads one of the game's files, such as "assets:/shaders/particles_simulate_compute.comp.spv".
using FileReader = std::function<core::Result<std::vector<std::byte>>(std::string_view path)>;

// Where a module that moves particles on the GPU left an emitter's particles (ADR 0066): a storage
// buffer of `slots` instances, as renderer::ParticleBatch::gpu_instances takes them, and with
// trail_seconds, a storage buffer of their trails, each keeping up to `trail_points` points, as
// renderer::TrailBatch::gpu_trails takes them. Only `count` slots from `first`, wrapping after the
// last, may hold living particles, and only they need drawing (ADR 0079); none, when nothing lives.
struct GpuParticles {
    rhi::BufferHandle instances;
    std::uint32_t count = 0;
    std::uint32_t first = 0;
    std::uint32_t slots = 0;
    rhi::BufferHandle trails;
    std::uint32_t trail_points = 0;
};

class ParticleSystem {
public:
    static constexpr std::string_view k_module_interface = "particles";

    virtual ~ParticleSystem() = default;

    // An emitter with no particles, at the start of its first cycle.
    [[nodiscard]] virtual core::Result<EmitterHandle> create_emitter(const EmitterDesc& desc) = 0;
    virtual void destroy_emitter(EmitterHandle emitter) = 0;

    // Moves the emitter's particles on by `seconds`, and while `emitting`, gives off new ones from
    // where `transform` places the emitter, from its space to the world's.
    virtual void update(EmitterHandle emitter, const core::Mat4& transform, float seconds,
                        bool emitting) = 0;

    // Gives off `count` particles at once, as a burst, up to the emitter's limit.
    virtual void burst(EmitterHandle emitter, const core::Mat4& transform, std::uint32_t count) = 0;

    // Removes every particle and starts the first cycle again.
    virtual void restart(EmitterHandle emitter) = 0;

    // The live particles after the last update, valid until the next call on the emitter.
    [[nodiscard]] virtual std::span<const Particle> particles(EmitterHandle emitter) const = 0;

    // Whether an emitter that doesn't loop has ended its cycle and its last particle has died.
    [[nodiscard]] virtual bool finished(EmitterHandle emitter) const = 0;

    // For a module that moves particles on the GPU (ADR 0066), called once after it is made, when
    // the game has a graphics device: the device, which outlives it, and a reader for its shaders.
    // Does nothing by default. A module that needs a device fails without one.
    [[nodiscard]] virtual core::Result<void> attach(rhi::Device& device,
                                                    const FileReader& read_file) {
        (void)device;
        (void)read_file;
        return {};
    }

    // Whether its particles live on the GPU: then particles() is empty, and record() gives them.
    // False by default.
    [[nodiscard]] virtual bool on_gpu() const {
        return false;
    }

    // Records into `commands`, outside render passes, the work that moves the emitter's particles
    // on by the time its updates gave since the last record, and gives off those they owe; and
    // gives where the particles are, for drawing in this frame. Nothing by default.
    [[nodiscard]] virtual GpuParticles record(EmitterHandle emitter, rhi::CommandList& commands) {
        (void)emitter;
        (void)commands;
        return {};
    }

    // With trail_seconds, where each particle was (ADR 0057): every live particle's trail, in the
    // order of particles(), one after another, each from its oldest point to its newest, without
    // where the particle is now; and how many points each has. Empty without trails. Valid until
    // the next call on the emitter.
    [[nodiscard]] virtual std::span<const core::Vec3> trail_points(EmitterHandle emitter) const = 0;
    [[nodiscard]] virtual std::span<const std::uint32_t> trail_lengths(
        EmitterHandle emitter) const = 0;
};

} // namespace dream::particles
