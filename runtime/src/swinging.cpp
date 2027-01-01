#include "dream/runtime/swinging.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "pose_tools.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <format>

namespace dream::runtime {
namespace {

using core::Mat4;
using core::Vec3;

// How hard a Wind of strength 1 blows, in meters per second each second.
constexpr float k_wind = 6.0f;

core::Result<void> read_chain(const ComponentData& data, Swinging::Chain& chain) {
    if (auto known =
            data.check_keys({"joints", "swings", "damping", "gravity", "wind", "radius", "end"});
        !known.has_value()) {
        return known;
    }
    SettingReader read(data);
    read.take([&] { return data.strings("joints"); }, chain.joints);
    read.number("swings", chain.swings);
    read.number("damping", chain.damping);
    read.number("gravity", chain.gravity);
    read.number("wind", chain.wind);
    read.number("radius", chain.radius);
    if (data.has("end")) {
        Vec3 end;
        read.vec3("end", end);
        chain.end = end;
    }
    if (chain.joints.empty()) {
        read.fail("'joints' must name the joint that each chain hangs by");
    }
    if (!(chain.swings > 0.0f) || !(chain.damping >= 0.0f) || !(chain.radius >= 0.0f)) {
        read.fail("'swings' must be over 0, and 'damping' and 'radius' can't be negative");
    }
    return read.result();
}

core::Result<void> read_ball(const ComponentData& data, Swinging::Ball& ball) {
    if (auto known = data.check_keys({"joint", "from", "to", "radius"}); !known.has_value()) {
        return known;
    }
    SettingReader read(data);
    read.text("joint", ball.joint);
    read.vec3("from", ball.from);
    ball.to = ball.from;
    read.vec3("to", ball.to);
    read.number("radius", ball.radius);
    if (!(ball.radius > 0.0f)) {
        read.fail("'radius' must be over 0");
    }
    return read.result();
}

core::Result<void> read_swinging(ComponentContext& context) {
    if (auto known = context.data.check_keys({"enabled", "chains", "balls"}); !known.has_value()) {
        return known;
    }
    Swinging swinging;
    SettingReader read(context.data);
    read.flag("enabled", swinging.enabled);
    const ComponentData chains = context.data.child("chains");
    for (const std::string& name : chains.tables()) {
        Swinging::Chain& chain = swinging.chains.emplace_back();
        if (auto done = read_chain(chains.child(name), chain); !done.has_value()) {
            return done;
        }
    }
    const ComponentData balls = context.data.child("balls");
    for (const std::string& name : balls.tables()) {
        Swinging::Ball& ball = swinging.balls.emplace_back();
        if (auto done = read_ball(balls.child(name), ball); !done.has_value()) {
            return done;
        }
    }
    if (swinging.chains.empty()) {
        read.fail("it needs 'chains', each a table with a name of its own");
    }
    if (auto done = read.result(); !done.has_value()) {
        return done;
    }
    context.world.registry().emplace_or_replace<Swinging>(context.entity, std::move(swinging));
    return {};
}

} // namespace

class SwingingJoints::Adjuster final : public PoseAdjuster {
public:
    explicit Adjuster(SwingingJoints& owner) : m_owner(owner) {}
    void adjust(Pose& pose) override {
        m_owner.adjust(pose);
    }
    void done(World& world) override {
        m_owner.done(world);
    }

private:
    SwingingJoints& m_owner;
};

SwingingJoints::SwingingJoints() = default;
SwingingJoints::~SwingingJoints() = default;

core::Result<void> SwingingJoints::initialize(App& app, Animation& animation) {
    auto module = app.create_module<spring_bones::SpringBones>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, animation, std::move(module).value());
}

core::Result<void> SwingingJoints::initialize(App& app, Animation& animation,
                                              std::unique_ptr<spring_bones::SpringBones> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "SwingingJoints needs a spring_bones module"};
    }
    m_live.clear();
    m_module = std::move(module);
    m_adjuster = std::make_shared<Adjuster>(*this);
    animation.add_adjuster(m_adjuster);
    app.scenes().register_component(
        "swinging", &read_swinging,
        {core::FieldInfo{.name = "enabled",
                         .kind = core::FieldKind::Flag,
                         .fallback = core::ConfigValue{true},
                         .help = "Whether its chains swing, or move as its clips have them"}});
    return {};
}

core::Result<std::unique_ptr<spring_bones::Springs>>
SwingingJoints::make(const Pose& pose, const Swinging& swinging) {
    const std::vector<std::int32_t>& parents = pose.skeleton.parents;
    const auto missing = [](const std::string& name) {
        return core::Error{core::ErrorCode::NotFound,
                           std::format("the model has no joint '{}'", name)};
    };
    std::deque<std::vector<std::int32_t>> joints; // The chains below point into them.
    std::vector<spring_bones::Chain> chains;
    for (const Swinging::Chain& chain : swinging.chains) {
        for (const std::string& name : chain.joints) {
            std::int32_t at = joint_named(pose.skeleton, name);
            if (at < 0) {
                return missing(name);
            }
            std::vector<std::int32_t>& down = joints.emplace_back();
            // On to the only joint under it, if there is one.
            while (at >= 0 && down.size() < parents.size()) {
                down.push_back(at);
                const auto below = std::ranges::find(parents, at);
                const bool forks = std::ranges::count(parents, at) != 1;
                at = forks ? -1 : static_cast<std::int32_t>(below - parents.begin());
            }
            Vec3 end;
            if (chain.end.has_value()) {
                end = *chain.end;
            } else if (down.size() > 1) {
                const Mat4& last = pose.rest[static_cast<std::size_t>(down.back())];
                const Vec3 before =
                    position_of(pose.rest[static_cast<std::size_t>(down[down.size() - 2])]);
                if (const std::optional<Mat4> inverse = core::inverse(last)) {
                    end = core::transform_direction(*inverse, position_of(last) - before);
                }
            }
            if (!(core::length(end) > 0.0f)) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("the chain at '{}' is one joint, so it needs an "
                                               "'end' for its bone",
                                               name)};
            }
            chains.push_back({.joints = down,
                              .end = end,
                              .swings = chain.swings,
                              .damping = chain.damping,
                              .gravity = chain.gravity,
                              .wind = chain.wind,
                              .radius = chain.radius});
        }
    }
    // Those nearer to the body first, as others may hang from them.
    const auto depth = [&](const spring_bones::Chain& chain) {
        std::size_t over = 0;
        for (std::int32_t at = chain.joints.front(); at >= 0 && over < parents.size(); ++over) {
            at = parents[static_cast<std::size_t>(at)];
        }
        return over;
    };
    std::ranges::stable_sort(chains, {}, depth);

    std::vector<spring_bones::Ball> balls;
    for (const Swinging::Ball& ball : swinging.balls) {
        const std::int32_t joint = joint_named(pose.skeleton, ball.joint);
        if (joint < 0) {
            return missing(ball.joint);
        }
        balls.push_back({.joint = joint, .from = ball.from, .to = ball.to, .radius = ball.radius});
    }
    return m_module->create(
        {.parents = parents, .rest = pose.rest, .chains = chains, .balls = balls});
}

void SwingingJoints::adjust(Pose& pose) {
    m_seconds = pose.seconds;
    Registry& registry = pose.world.registry();
    Swinging* const swinging = registry.try_get<Swinging>(pose.entity);
    if (swinging == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Swinging");
    Live& live =
        m_live[{pose.world.id(), static_cast<std::uint32_t>(entt::to_integral(pose.entity))}];
    live.seen = m_update;
    if (live.skeleton != &pose.skeleton || std::exchange(swinging->changed, false)) {
        live.skeleton = &pose.skeleton;
        live.springs.reset();
        auto made = make(pose, *swinging);
        swinging->failed = !made.has_value();
        if (made.has_value()) {
            live.springs = std::move(made).value();
        } else {
            DREAM_LOG_ERROR("Entity {}'s swinging: {}", entt::to_integral(pose.entity),
                            made.error().message);
        }
    }
    if (live.springs == nullptr) {
        return;
    }
    if (!swinging->enabled) {
        live.springs->settle();
        return;
    }

    spring_bones::Step step{.to_world = matrix_now(registry, pose.entity),
                            .gravity = m_gravity,
                            .seconds = pose.seconds};
    const auto winds = registry.view<const Wind>();
    if (const Entity blows = winds.front(); blows != k_no_entity) {
        const Wind& wind = winds.get<const Wind>(blows);
        const Vec3 along{wind.direction.x, 0.0f, wind.direction.z};
        if (const float length = core::length(along); length > 0.0f) {
            // Gusts come along with the wind, so that two people don't feel one at once.
            const float at = m_time - core::dot(position_of(step.to_world), along / length) * 0.15f;
            const float gust = 0.6f * std::sin(at * 1.7f) + 0.4f * std::sin(at * 4.3f + 1.0f);
            step.wind = along * (k_wind * wind.strength * std::max(1.0f + wind.gusts * gust, 0.0f) /
                                 length);
        }
    }
    live.springs->move(step, pose.joints);
}

void SwingingJoints::done(World& world) {
    m_time += std::exchange(m_seconds, 0.0f);
    m_worlds.note(world);
    std::erase_if(m_live, [&](const auto& kept) {
        return kept.first.first == world.id() ? kept.second.seen != m_update
                                              : m_worlds.destroyed(kept.first.first);
    });
    m_worlds.prune();
    ++m_update;
}

} // namespace dream::runtime
