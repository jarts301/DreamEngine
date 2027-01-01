#include "dream/core/config.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/spring_bones/spring_bones.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace spring_bones;
using core::Mat4;
using core::Quat;
using core::Vec3;

// It moves in steps of about this long, in seconds, so that it looks the same at any frame rate.
constexpr float k_step = 1.0f / 120.0f;
// A frame that took longer, such as after loading, counts as this.
constexpr float k_longest = 0.1f;
// What moves farther than this in one frame, in meters, was put there, and didn't go.
constexpr float k_jump = 2.0f;
constexpr float k_tiny = 1e-5f;

Vec3 position_of(const Mat4& m) {
    return {m.columns[3].x, m.columns[3].y, m.columns[3].z};
}

// The place on a line nearest to a point.
Vec3 nearest(Vec3 from, Vec3 to, Vec3 point) {
    const Vec3 way = to - from;
    const float squared = core::dot(way, way);
    const float part = squared > k_tiny * k_tiny
                           ? std::clamp(core::dot(point - from, way) / squared, 0.0f, 1.0f)
                           : 0.0f;
    return from + way * part;
}

// A chain, as the far ends of its bones: each is drawn by a spring to where the clips have it, as
// seen from the bone before, and keeps its distance to that.
struct Swinging {
    std::vector<std::size_t> joints;
    Vec3 end;
    float stiffness = 0.0f;
    float drag = 0.0f;
    float gravity = 1.0f;
    float wind = 1.0f;
    // For each bone, how near its end may come to each ball, in the model's measure.
    std::vector<float> room;
    // For each bone's joint, from its turn to how the model's up at rest lies under it.
    std::vector<Vec3> up;
    // Each joint that moves along, and with which of the bones.
    std::vector<std::pair<std::size_t, std::size_t>> carried;

    // In the world: the bones' ends and how fast they move, and where the clips had each joint and
    // the last end.
    std::vector<Vec3> ends;
    std::vector<Vec3> speeds;
    std::vector<Vec3> posed;
};

class DampedSprings final : public Springs {
public:
    DampedSprings(std::vector<Swinging> chains, std::vector<Ball> balls)
        : m_chains(std::move(chains)), m_balls(std::move(balls)) {}

    void move(const Step& step, std::span<Mat4> joints) override {
        const std::optional<Mat4> inverse = core::inverse(step.to_world);
        if (!inverse.has_value()) {
            return;
        }
        // Chains that hang from others find them moved already.
        for (Swinging& chain : m_chains) {
            move(chain, step, *inverse, joints);
        }
        m_settles = false;
    }

    void settle() override {
        m_settles = true;
    }

private:
    void move(Swinging& chain, const Step& step, const Mat4& inverse, std::span<Mat4> joints) {
        const std::size_t count = chain.joints.size();
        m_posed.clear();
        for (const std::size_t joint : chain.joints) {
            m_posed.push_back(core::transform_point(step.to_world, position_of(joints[joint])));
        }
        m_posed.push_back(
            core::transform_point(step.to_world * joints[chain.joints.back()], chain.end));
        if (m_settles || core::length(m_posed.front() - chain.posed.front()) > k_jump) {
            chain.posed = m_posed;
            chain.ends.assign(m_posed.begin() + 1, m_posed.end());
            chain.speeds.assign(count, Vec3{});
        }

        // What pulls on each bone, which doesn't change much in a frame.
        const Quat turned = core::rotation_of(step.to_world);
        m_pulls.clear();
        for (std::size_t bone = 0; bone < count; ++bone) {
            // Gravity as the chain was made with pulls toward where the model's feet are for it
            // now.
            const Vec3 up = core::rotate(turned * core::rotation_of(joints[chain.joints[bone]]),
                                         chain.up[bone]);
            m_pulls.push_back((step.gravity + up * core::length(step.gravity)) * chain.gravity +
                              step.wind * chain.wind);
        }
        const float scale =
            core::length(core::transform_direction(step.to_world, Vec3{0.0f, 1.0f, 0.0f}));
        m_lines.clear();
        for (const Ball& ball : m_balls) {
            const Mat4 at = step.to_world * joints[static_cast<std::size_t>(ball.joint)];
            m_lines.emplace_back(core::transform_point(at, ball.from),
                                 core::transform_point(at, ball.to));
        }

        const float seconds = std::clamp(step.seconds, 0.0f, k_longest);
        const int steps = static_cast<int>(std::ceil(seconds / k_step - 1e-3f));
        for (int i = 1; i <= steps; ++i) {
            swing(chain, seconds / static_cast<float>(steps),
                  static_cast<float>(i) / static_cast<float>(steps), scale);
        }
        chain.posed = m_posed;

        // How each bone is turned from where its clips have it.
        m_moves.clear();
        Quat turn;
        Vec3 head = m_posed.front();
        for (std::size_t bone = 0; bone < count; ++bone) {
            const Vec3 way = core::rotate(turn, m_posed[bone + 1] - m_posed[bone]);
            const float length = core::length(way);
            const Vec3 to = chain.ends[bone] - head;
            const float far = core::length(to);
            if (length > k_tiny && far > k_tiny) {
                turn = core::normalized(core::rotation_between(way, to) * turn);
            }
            const Quat in_model = core::conjugate(turned) * turn * turned;
            m_moves.push_back(core::translation(core::transform_point(inverse, head)) *
                              core::rotation(in_model) *
                              core::translation(-position_of(joints[chain.joints[bone]])));
            head = far > k_tiny ? head + to * (length / far) : head + way;
        }
        for (const auto& [joint, bone] : chain.carried) {
            joints[joint] = m_moves[bone] * joints[joint];
        }
    }

    // Moves a chain on by `h` seconds, to `part` of the way through the frame.
    void swing(Swinging& chain, float h, float part, float scale) {
        const auto posed = [&](std::size_t at) {
            return core::lerp(chain.posed[at], m_posed[at], part);
        };
        Quat turn;
        Vec3 head = posed(0);
        for (std::size_t bone = 0; bone < chain.joints.size(); ++bone) {
            const Vec3 way = core::rotate(turn, posed(bone + 1) - posed(bone));
            const float length = core::length(way);
            Vec3& end = chain.ends[bone];
            Vec3& speed = chain.speeds[bone];
            if (length < k_tiny) {
                end = head;
                speed = {};
                continue;
            }
            // As the spring and the drag will be at the end of the step, which no stiffness can
            // make go wild.
            const Vec3 pull = (head + way - end) * chain.stiffness + m_pulls[bone];
            speed = (speed + pull * h) / (1.0f + h * chain.drag + h * h * chain.stiffness);
            const Vec3 before = end;
            end = end + speed * h;
            const auto keep_length = [&] {
                const Vec3 to = end - head;
                const float far = core::length(to);
                end = far > k_tiny ? head + to * (length / far) : head + way;
            };
            keep_length();
            bool touched = false;
            for (std::size_t ball = 0; ball < m_lines.size(); ++ball) {
                const float room = chain.room[bone * m_lines.size() + ball] * scale;
                const Vec3 middle = nearest(m_lines[ball].first, m_lines[ball].second, end);
                const Vec3 out = end - middle;
                const float far = core::length(out);
                if (far < room && far > k_tiny) {
                    end = middle + out * (room / far);
                    touched = true;
                }
            }
            if (touched) {
                keep_length();
            }
            speed = (end - before) / h;
            turn = core::normalized(core::rotation_between(way, end - head) * turn);
            head = end;
        }
    }

    std::vector<Swinging> m_chains;
    std::vector<Ball> m_balls;
    bool m_settles = true;
    // For the chain that moves.
    std::vector<Vec3> m_posed;
    std::vector<Vec3> m_pulls;
    std::vector<std::pair<Vec3, Vec3>> m_lines;
    std::vector<Mat4> m_moves;
};

class DampedSpringBones final : public SpringBones {
public:
    core::Result<std::unique_ptr<Springs>> create(const SpringsDesc& desc) override {
        const std::size_t count = desc.parents.size();
        const auto exists = [count](std::int32_t joint) {
            return joint >= 0 && static_cast<std::size_t>(joint) < count;
        };
        const auto wrong = [](const char* why) {
            return core::Error{core::ErrorCode::InvalidArgument, why};
        };
        if (desc.rest.size() != count) {
            return wrong("Springs need each joint at rest");
        }
        for (const Ball& ball : desc.balls) {
            if (!exists(ball.joint)) {
                return wrong("A ball is on a joint that isn't there");
            }
        }
        std::vector<Swinging> chains;
        for (const Chain& chain : desc.chains) {
            if (chain.joints.empty() || !std::ranges::all_of(chain.joints, exists)) {
                return wrong("A chain has a joint that isn't there");
            }
            const float turns = 2.0f * core::k_pi * std::max(chain.swings, 0.0f);
            Swinging made{.joints = {chain.joints.begin(), chain.joints.end()},
                          .end = chain.end,
                          .stiffness = turns * turns,
                          .drag = 2.0f * std::max(chain.damping, 0.0f) * turns,
                          .gravity = chain.gravity,
                          .wind = chain.wind};
            for (std::size_t bone = 0; bone < made.joints.size(); ++bone) {
                const Mat4& rest = desc.rest[made.joints[bone]];
                made.up.push_back(
                    core::rotate(core::conjugate(core::rotation_of(rest)), Vec3{0.0f, 1.0f, 0.0f}));
                const Vec3 end = bone + 1 < made.joints.size()
                                     ? position_of(desc.rest[made.joints[bone + 1]])
                                     : core::transform_point(rest, made.end);
                for (const Ball& ball : desc.balls) {
                    const Mat4& at = desc.rest[static_cast<std::size_t>(ball.joint)];
                    const Vec3 middle = nearest(core::transform_point(at, ball.from),
                                                core::transform_point(at, ball.to), end);
                    made.room.push_back(
                        std::min(ball.radius + chain.radius, core::length(end - middle)));
                }
            }
            // Each joint goes with the nearest over it that is in the chain, itself included.
            for (std::size_t joint = 0; joint < count; ++joint) {
                auto at = static_cast<std::int32_t>(joint);
                for (std::size_t steps = 0; exists(at) && steps <= count; ++steps) {
                    const auto found = std::ranges::find(made.joints, static_cast<std::size_t>(at));
                    if (found != made.joints.end()) {
                        made.carried.emplace_back(
                            joint, static_cast<std::size_t>(found - made.joints.begin()));
                        break;
                    }
                    at = desc.parents[static_cast<std::size_t>(at)];
                }
            }
            made.posed.resize(made.joints.size() + 1);
            made.ends.resize(made.joints.size());
            made.speeds.resize(made.joints.size());
            chains.push_back(std::move(made));
        }
        return std::unique_ptr<Springs>{std::make_unique<DampedSprings>(
            std::move(chains), std::vector<Ball>(desc.balls.begin(), desc.balls.end()))};
    }
};

core::Result<std::unique_ptr<SpringBones>> create(const core::Config& /*config*/) {
    return std::unique_ptr<SpringBones>{std::make_unique<DampedSpringBones>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_spring_bones_damped(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<SpringBones>{.name = "damped", .create = &create});
}

} // namespace dream::modules
