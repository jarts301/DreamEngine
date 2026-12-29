// Behind a character: over its shoulder, or turning around it, and from one to the other
// (ADR 0160).

#include "dream/camera_rig/camera_rig.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace dream::modules {
namespace {

using namespace camera_rig;
using core::Vec3;

// Where the camera is from the character's feet, and how it sees.
struct Framing {
    float height = 1.5f;   // Up to the point it turns around.
    float side = 0.0f;     // To the right of that.
    float distance = 3.0f; // Behind it.
    float fov = 60.0f;     // Degrees, from top to bottom.
    float lag = 0.0f;      // Seconds it trails behind the character.
};

struct Settings {
    Framing shoulder{.height = 1.55f, .side = 0.45f, .distance = 2.2f, .fov = 60.0f, .lag = 0.0f};
    Framing aim{.height = 1.55f, .side = 0.5f, .distance = 1.1f, .fov = 42.0f, .lag = 0.0f};
    Framing orbit{.height = 1.45f, .side = 0.0f, .distance = 4.2f, .fov = 60.0f, .lag = 0.12f};
    float lowest_pitch = core::radians(-70.0f);
    float highest_pitch = core::radians(60.0f);
    float blend_seconds = 0.45f;
    float aim_seconds = 0.18f;
    // The room it keeps to walls, which must be more than the camera's z_near, or it sees into
    // them.
    float radius = 0.2f;
    // How soon it is back where it was once nothing is in the way any more.
    float recover_seconds = 0.25f;
    // How soon steps the character climbs reach the camera, so that stairs don't shake it.
    float step_seconds = 0.12f;
    // How soon it turns to what it locks on to.
    float lock_seconds = 0.12f;
};

Framing mix(const Framing& a, const Framing& b, float t) {
    return Framing{
        .height = std::lerp(a.height, b.height, t),
        .side = std::lerp(a.side, b.side, t),
        .distance = std::lerp(a.distance, b.distance, t),
        .fov = std::lerp(a.fov, b.fov, t),
        .lag = std::lerp(a.lag, b.lag, t),
    };
}

float smooth(float t) {
    return t * t * (3.0f - 2.0f * t);
}

// How much of the way to go in `seconds`, for something that goes about two thirds of it in `span`,
// whatever the frame rate.
float share(float seconds, float span) {
    return span > 0.0f ? 1.0f - std::exp(-seconds / span) : 1.0f;
}

// The shortest way from one angle to another.
float turn_between(float from, float to) {
    return std::remainder(to - from, core::k_two_pi);
}

class ThirdPersonRig final : public CameraRig {
public:
    explicit ThirdPersonRig(const Settings& settings) : m_settings(settings) {}

    void set_view(View view, bool at_once) override {
        m_view = view;
        if (at_once) {
            m_orbit = view == View::Orbit ? 1.0f : 0.0f;
        }
    }
    View view() const override {
        return m_view;
    }

    void set_direction(float yaw, float pitch) override {
        m_yaw = std::remainder(yaw, core::k_two_pi);
        m_pitch = std::clamp(pitch, m_settings.lowest_pitch, m_settings.highest_pitch);
    }
    float yaw() const override {
        return m_yaw;
    }
    float pitch() const override {
        return m_pitch;
    }

    void reset() override {
        m_subject.reset();
        m_clear = 1.0f;
    }

    std::optional<CameraPose> update(const RigInput& input, const Obstacles& obstacles) override {
        const float seconds = std::max(input.seconds, 0.0f);
        const bool orbit = m_view == View::Orbit;
        m_orbit = toward(m_orbit, orbit ? 1.0f : 0.0f, seconds, m_settings.blend_seconds);
        m_aim =
            toward(m_aim, input.aiming && !orbit ? 1.0f : 0.0f, seconds, m_settings.aim_seconds);
        const Framing framing = mix(mix(m_settings.shoulder, m_settings.aim, smooth(m_aim)),
                                    m_settings.orbit, smooth(m_orbit));

        const Vec3 subject = follow(input.subject, framing.lag, seconds);
        const Vec3 pivot = subject + Vec3{0.0f, framing.height, 0.0f};
        turn(input, pivot, seconds);

        const core::Quat rotation = look_rotation(m_yaw, m_pitch);
        const Vec3 right = core::rotate(rotation, Vec3{1.0f, 0.0f, 0.0f});
        const Vec3 back = core::rotate(rotation, Vec3{0.0f, 0.0f, 1.0f});

        // To the shoulder first, then back from it, so a wall beside the character moves the camera
        // in behind it rather than into the wall.
        const float side =
            framing.side > 0.0f
                ? obstacles.clear_distance(pivot, right, framing.side, m_settings.radius)
                : 0.0f;
        const Vec3 shoulder = pivot + right * side;
        const float room =
            obstacles.clear_distance(shoulder, back, framing.distance, m_settings.radius);
        // Nearer at once, or it would be in the wall for a moment, but back again slowly, so that
        // passing a post doesn't make it jump twice.
        const float clear = framing.distance > 0.0f ? room / framing.distance : 1.0f;
        m_clear = clear < m_clear
                      ? clear
                      : m_clear + (clear - m_clear) * share(seconds, m_settings.recover_seconds);

        return CameraPose{
            .position = shoulder + back * (framing.distance * m_clear),
            .rotation = rotation,
            .vertical_fov_degrees = framing.fov,
        };
    }

private:
    static float toward(float from, float to, float seconds, float span) {
        const float most = span > 0.0f ? seconds / span : 1.0f;
        return from + std::clamp(to - from, -most, most);
    }

    // Where the character is for the camera, a little behind where it is.
    Vec3 follow(Vec3 subject, float lag, float seconds) {
        // Further than this it was moved, rather than walked.
        constexpr float k_jump = 4.0f;
        if (!m_subject.has_value() || core::length(subject - *m_subject) > k_jump) {
            m_subject = subject;
            return subject;
        }
        const Vec3 way = subject - *m_subject;
        const float across = share(seconds, lag);
        const float up = share(seconds, std::max(lag, m_settings.step_seconds));
        *m_subject = *m_subject + Vec3{way.x * across, way.y * up, way.z * across};
        return *m_subject;
    }

    void turn(const RigInput& input, Vec3 pivot, float seconds) {
        if (!input.lock_on.has_value()) {
            set_direction(m_yaw - input.turn.x, m_pitch + input.turn.y);
            return;
        }
        const Vec3 way = *input.lock_on - pivot;
        const float across = std::sqrt(way.x * way.x + way.z * way.z);
        // Right above or below, any direction will do.
        if (across < 0.1f) {
            return;
        }
        const float part = share(seconds, m_settings.lock_seconds);
        const float yaw = std::atan2(-way.x, -way.z);
        // Looking down a little, so the character isn't in front of what it is locked on to.
        const float pitch = std::atan2(way.y, across) - core::radians(10.0f);
        set_direction(
            m_yaw + turn_between(m_yaw, yaw) * part,
            m_pitch +
                (std::clamp(pitch, core::radians(-45.0f), core::radians(30.0f)) - m_pitch) * part);
    }

    Settings m_settings;
    View m_view = View::OverShoulder;
    // How far each change has come, from 0 to 1.
    float m_orbit = 0.0f;
    float m_aim = 0.0f;
    float m_yaw = 0.0f;
    float m_pitch = core::radians(-10.0f);
    // The part of its distance that it has room for.
    float m_clear = 1.0f;
    std::optional<Vec3> m_subject;
};

// Reads one setting, keeping the first mistake.
class Reader {
public:
    explicit Reader(const core::Config& config) : m_config(config) {}

    void number(std::string_view name, float& into, float lowest, float highest) {
        const std::string key = std::format("camera_rig.third_person.{}", name);
        if (!m_config.contains(key) || m_failed.has_value()) {
            return;
        }
        const std::optional<double> value = m_config.get_float(key);
        if (!value.has_value() || !(*value >= lowest && *value <= highest)) {
            m_failed = core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Setting '{}' must be a number from {} to {}", key, lowest, highest)};
            return;
        }
        into = static_cast<float>(*value);
    }

    void degrees(std::string_view name, float& radians, float lowest, float highest) {
        float value = radians * (180.0f / core::k_pi);
        number(name, value, lowest, highest);
        radians = core::radians(value);
    }

    void framing(std::string_view table, Framing& into) {
        number(std::format("{}.height", table), into.height, 0.0f, 100.0f);
        number(std::format("{}.side", table), into.side, 0.0f, 100.0f);
        number(std::format("{}.distance", table), into.distance, 0.0f, 100.0f);
        number(std::format("{}.fov", table), into.fov, 5.0f, 150.0f);
        number(std::format("{}.lag", table), into.lag, 0.0f, 5.0f);
    }

    [[nodiscard]] const std::optional<core::Error>& failed() const {
        return m_failed;
    }

private:
    const core::Config& m_config;
    std::optional<core::Error> m_failed;
};

core::Result<std::unique_ptr<CameraRig>> create(const core::Config& config) {
    Settings settings;
    Reader read(config);
    read.framing("over_shoulder", settings.shoulder);
    read.framing("aim", settings.aim);
    read.framing("orbit", settings.orbit);
    read.degrees("lowest_pitch", settings.lowest_pitch, -89.0f, 0.0f);
    read.degrees("highest_pitch", settings.highest_pitch, 0.0f, 89.0f);
    read.number("blend_seconds", settings.blend_seconds, 0.0f, 10.0f);
    read.number("aim_seconds", settings.aim_seconds, 0.0f, 10.0f);
    read.number("radius", settings.radius, 0.01f, 5.0f);
    read.number("recover_seconds", settings.recover_seconds, 0.0f, 10.0f);
    read.number("step_seconds", settings.step_seconds, 0.0f, 10.0f);
    read.number("lock_seconds", settings.lock_seconds, 0.0f, 10.0f);
    if (read.failed().has_value()) {
        return *read.failed();
    }
    return std::unique_ptr<CameraRig>{std::make_unique<ThirdPersonRig>(settings)};
}

} // namespace

[[nodiscard]] core::Result<void> register_camera_rig_third_person(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<CameraRig>{.name = "third_person", .create = &create});
}

} // namespace dream::modules
