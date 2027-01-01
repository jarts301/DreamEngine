#pragma once

#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/world.h"
#include "dream/spring_bones/spring_bones.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::runtime {

class Animation;
class App;
struct ModelSkeleton;
struct Pose;

// Has joints of an entity's model swing after the rest of it, such as hair, a coat or a tail (ADR
// 0199). For an entity with an Animator. In scene files, each chain and ball with a name of its own
// choosing, and all but the joints optional:
//
//     [entities.hero.swinging.chains.hair]
//     joints = ["hair_l", "hair_r"]   # Each hangs by this one, and goes on down to its tip, or to
//                                     # where it forks.
//     swings = 2.0                    # A second. More is stiffer.
//     damping = 0.4                   # 0 swings on and on, and 1 doesn't swing past.
//     gravity = 1.0                   # How much it feels them.
//     wind = 1.0
//     radius = 0.02                   # How thick it is, in the model's measure.
//     end = [0.0, 0.1, 0.0]           # Where the last joint's bone ends, in its space. As long as
//                                     # the one before, if nothing says so.
//
//     [entities.hero.swinging.balls.head]   # What they stay out of.
//     joint = "head"
//     radius = 0.12
//     from = [0.0, 0.0, 0.0]          # A line of balls, in the joint's space.
//     to = [0.0, 0.1, 0.0]
struct Swinging {
    struct Chain {
        std::vector<std::string> joints;
        float swings = 2.0f;
        float damping = 0.4f;
        float gravity = 1.0f;
        float wind = 1.0f;
        float radius = 0.0f;
        std::optional<core::Vec3> end;
    };
    struct Ball {
        std::string joint;
        core::Vec3 from;
        core::Vec3 to;
        float radius = 0.1f;
    };
    // Read at the entity's first update. Set `changed` after a change to them.
    std::vector<Chain> chains;
    std::vector<Ball> balls;
    bool changed = false;

    // While false, the clips alone move the joints.
    bool enabled = true;

    // Set by SwingingJoints if it couldn't be made, after logging why.
    bool failed = false;
};

// Swings joints with the project's spring_bones module, chosen by its list in dream.toml, such as
// `spring_bones = ["damped", "null"]`. Animation::update moves them once initialized. The scene's
// Wind blows them about.
//
//     on_start:   animation.initialize(app);
//                 ragdolls.initialize(app, animation, physics);   // If any, before this.
//                 swinging.initialize(app, animation);            // Before the scene loads.
//
// docs/guides/faces.md explains it.
class SwingingJoints {
public:
    SwingingJoints();
    ~SwingingJoints();
    SwingingJoints(const SwingingJoints&) = delete;
    SwingingJoints& operator=(const SwingingJoints&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app, Animation& animation);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, Animation& animation,
                                                std::unique_ptr<spring_bones::SpringBones> module);

    // In meters per second each second.
    void set_gravity(core::Vec3 gravity) noexcept {
        m_gravity = gravity;
    }

private:
    class Adjuster;
    struct Live {
        std::unique_ptr<spring_bones::Springs> springs;
        const ModelSkeleton* skeleton = nullptr;
        std::uint64_t seen = 0;
    };

    void adjust(Pose& pose);
    void done(World& world);
    [[nodiscard]] core::Result<std::unique_ptr<spring_bones::Springs>>
    make(const Pose& pose, const Swinging& swinging);

    std::unique_ptr<spring_bones::SpringBones> m_module;
    std::shared_ptr<Adjuster> m_adjuster;
    core::Vec3 m_gravity{0.0f, -9.81f, 0.0f};
    // By World::id and entity.
    std::map<std::pair<std::uint64_t, std::uint32_t>, Live> m_live;
    WorldLifetimes m_worlds;
    std::uint64_t m_update = 0;
    // For the gusts.
    float m_time = 0.0f;
    float m_seconds = 0.0f;
};

} // namespace dream::runtime
