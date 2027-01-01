#include "dream/runtime/animation.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "pose_tools.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <utility>

namespace dream::runtime {
namespace {

core::Result<void> read_animator(ComponentContext& context) {
    if (core::Result<void> known =
            context.data.check_keys(
                {"clip", "speed", "loop", "playing", "time", "root_motion", "root_joint"});
        !known.has_value()) {
        return known;
    }
    Animator animator;
    core::Result<std::string> clip = context.data.text("clip", "");
    const core::Result<float> speed = context.data.number("speed", animator.speed);
    const core::Result<bool> loop = context.data.flag("loop", animator.loop);
    const core::Result<bool> playing = context.data.flag("playing", animator.playing);
    const core::Result<float> time = context.data.number("time", animator.time);
    const core::Result<std::string> root_motion = context.data.text("root_motion", "transform");
    core::Result<std::string> root_joint = context.data.text("root_joint", "");
    for (const core::Error* error : {clip.has_value() ? nullptr : &clip.error(),
                                     speed.has_value() ? nullptr : &speed.error(),
                                     loop.has_value() ? nullptr : &loop.error(),
                                     playing.has_value() ? nullptr : &playing.error(),
                                     time.has_value() ? nullptr : &time.error(),
                                     root_motion.has_value() ? nullptr : &root_motion.error(),
                                     root_joint.has_value() ? nullptr : &root_joint.error()}) {
        if (error != nullptr) {
            return *error;
        }
    }
    if (root_motion.value() == "transform") {
        animator.root_motion = RootMotion::Transform;
    } else if (root_motion.value() == "delta") {
        animator.root_motion = RootMotion::Delta;
    } else if (root_motion.value() == "off") {
        animator.root_motion = RootMotion::Off;
    } else {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("root_motion is \"transform\", \"delta\" or \"off\", not "
                                       "\"{}\"",
                                       root_motion.value())};
    }
    animator.root_joint = std::move(root_joint).value();
    animator.clip = std::move(clip).value();
    animator.speed = speed.value();
    animator.loop = loop.value();
    animator.playing = playing.value();
    animator.time = time.value();
    context.world.registry().emplace_or_replace<Animator>(context.entity, std::move(animator));
    return {};
}

core::Result<AnimationGraphAsset> load_graph(AssetLoadContext& context) {
    const auto file = context.files.read(context.path);
    if (!file.has_value()) {
        return file.error();
    }
    const auto* const text = reinterpret_cast<const char*>(file.value().data());
    return AnimationGraphAsset{std::string(text, file.value().size())};
}

core::Result<void> read_animator_graph(ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys({"graph"}); !known.has_value()) {
        return known;
    }
    const core::Result<std::string> path = context.data.text("graph");
    if (!path.has_value()) {
        return path.error();
    }
    auto graph = context.assets.load<AnimationGraphAsset>(path.value());
    if (!graph.has_value()) {
        return graph.error();
    }
    context.world.registry().emplace_or_replace<AnimatorGraph>(
        context.entity, AnimatorGraph{.graph = std::move(graph).value()});
    return {};
}

core::Result<void> read_attached(ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys({"joint", "position", "rotation"});
        !known.has_value()) {
        return known;
    }
    AttachedToJoint attached;
    core::Vec3 rotation;
    SettingReader read(context.data);
    read.take([&] { return context.data.text("joint"); }, attached.joint);
    read.vec3("position", attached.position);
    read.vec3("rotation", rotation);
    if (core::Result<void> done = read.result(); !done.has_value()) {
        return done;
    }
    attached.rotation = quat_from_euler_degrees(rotation);
    context.world.registry().emplace_or_replace<AttachedToJoint>(context.entity,
                                                                 std::move(attached));
    return {};
}

std::optional<std::size_t> clip_index(const ModelAsset& model, std::string_view name) {
    const auto found = std::ranges::find(model.clips, name, &ModelClip::name);
    if (found == model.clips.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(found - model.clips.begin());
}

// A clip's time after `seconds` more, wrapped or held at the ends.
float advance(float time, float seconds, float duration, bool loop, bool& playing) {
    time += seconds;
    if (duration <= 0.0f) {
        return 0.0f;
    }
    if (loop) {
        time = std::fmod(time, duration);
        return time < 0.0f ? time + duration : time;
    }
    if (time >= duration || time <= 0.0f) {
        playing = false;
    }
    return std::clamp(time, 0.0f, duration);
}

// Adds the events a clip passes as it plays from `time` by `step` seconds of its own (ADR 0069):
// those from `time` up to before where it stops, or down to after it when going backward. A clip
// that runs out passes its end too, and a looping one passes its end and start as it wraps, but
// never laps more than once.
void pass_events(const ModelClip& clip, Entity entity, float time, float step, bool loop,
                 std::vector<AnimationEvent>& out) {
    const float duration = clip.duration;
    if (clip.events.empty() || step == 0.0f || duration <= 0.0f) {
        return;
    }
    const auto fire = [&](const ClipEvent& event) {
        out.push_back(AnimationEvent{
            .entity = entity, .clip = clip.name, .name = event.name, .time = event.time});
    };
    // Forward over [from, to), or [from, to] with `closed`; backward over (to, from], or [to,
    // from] with `closed`.
    const auto forward = [&](float from, float to, bool closed) {
        for (const ClipEvent& event : clip.events) {
            if (event.time >= from && (event.time < to || (closed && event.time <= to))) {
                fire(event);
            }
        }
    };
    const auto backward = [&](float from, float to, bool closed) {
        for (auto event = clip.events.rbegin(); event != clip.events.rend(); ++event) {
            if (event->time <= from && (event->time > to || (closed && event->time >= to))) {
                fire(*event);
            }
        }
    };
    const float length = loop ? std::min(std::abs(step), duration) : std::abs(step);
    if (step > 0.0f) {
        const float end = time + length;
        if (end < duration) {
            forward(time, end, false);
        } else {
            forward(time, duration, true);
            if (loop) {
                forward(0.0f, std::min(end - duration, time), false);
            }
        }
    } else {
        const float end = time - length;
        if (end > 0.0f) {
            backward(time, end, false);
        } else {
            backward(time, 0.0f, true);
            if (loop) {
                backward(duration, std::max(end + duration, time), false);
            }
        }
    }
}

// Root motion (ADR 0068) measures turns about the model's up axis, Y, as headings in its ground
// plane: 0 along +Z, growing toward +X.
float heading(core::Vec3 direction) {
    return std::atan2(direction.x, direction.z);
}

// Between -pi and pi.
float wrapped_angle(float radians) {
    return std::remainder(radians, 2.0f * std::numbers::pi_v<float>);
}

// Turns a vector about Y, toward +X from +Z for a positive angle.
core::Vec3 turned_about_up(core::Vec3 v, float radians) {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return {v.x * c + v.z * s, v.y, v.z * c - v.x * s};
}

// A track's value at a time, between its keys as the animation module plays them: linearly, and
// rotations along the shortest arc. An empty track keeps the rest value.
template <typename Value, typename Mix>
Value sample(const std::vector<animation::Key<Value>>& keys, Value rest, float time, Mix mix) {
    if (keys.empty()) {
        return rest;
    }
    if (time <= keys.front().time) {
        return keys.front().value;
    }
    if (time >= keys.back().time) {
        return keys.back().value;
    }
    const auto next = std::ranges::upper_bound(keys, time, {}, &animation::Key<Value>::time);
    const auto last = next - 1;
    const float span = next->time - last->time;
    return mix(last->value, next->value, span > 0.0f ? (time - last->time) / span : 0.0f);
}

core::Vec3 mix_positions(core::Vec3 a, core::Vec3 b, float t) {
    return core::lerp(a, b, t);
}

core::Quat mix_rotations(core::Quat a, core::Quat b, float t) {
    if (core::dot(a, b) < 0.0f) {
        b = core::Quat{-b.x, -b.y, -b.z, -b.w};
    }
    return core::normalized(core::Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                       a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
}

} // namespace

Animation::Animation() = default;

Animation::~Animation() {
    for (auto& [key, live] : m_live) {
        release(live);
    }
    if (m_system != nullptr) {
        for (auto& [key, built] : m_built_graphs) {
            if (built.graph.is_valid()) {
                m_graphs->destroy_graph(built.graph);
            }
        }
        for (auto& [model, built] : m_built) {
            for (const animation::ClipHandle clip : built.clips) {
                m_system->destroy_clip(clip);
            }
            m_system->destroy_skeleton(built.skeleton);
        }
    }
}

core::Result<void> Animation::initialize(App& app) {
    core::Result<std::unique_ptr<animation::AnimationSystem>> system =
        app.create_module<animation::AnimationSystem>();
    if (!system.has_value()) {
        return system.error();
    }
    if (app.has_module<animation_graph::AnimationGraphs>()) {
        core::Result<std::unique_ptr<animation_graph::AnimationGraphs>> graphs =
            app.create_module<animation_graph::AnimationGraphs>();
        if (!graphs.has_value()) {
            return graphs.error();
        }
        set_graphs(std::move(graphs).value());
    }
    return initialize(app, std::move(system).value());
}

core::Result<void> Animation::initialize(App& app,
                                         std::unique_ptr<animation::AnimationSystem> system) {
    if (system == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Animation needs a module"};
    }
    m_system = std::move(system);
    app.assets().register_loader<AnimationGraphAsset>(&load_graph);
    app.scenes().register_component("animator", &read_animator);
    app.scenes().register_component("animator_graph", &read_animator_graph);
    app.scenes().register_component("attached", &read_attached);
    return {};
}

void Animation::set_graphs(std::unique_ptr<animation_graph::AnimationGraphs> graphs) {
    for (auto& [key, live] : m_live) {
        release_instance(live);
    }
    for (auto& [key, built] : m_built_graphs) {
        if (built.graph.is_valid()) {
            m_graphs->destroy_graph(built.graph);
        }
    }
    m_built_graphs.clear();
    m_graphs = std::move(graphs);
}

Animation::Built* Animation::build(const AssetRef<ModelAsset>& model) {
    if (const auto found = m_built.find(model.get()); found != m_built.end()) {
        return &found->second;
    }
    const ModelSkeleton& skeleton = model->skeleton;
    const core::Result<animation::SkeletonHandle> made =
        m_system->create_skeleton(animation::SkeletonDesc{.parents = skeleton.parents,
                                                          .rest_pose = skeleton.rest_pose,
                                                          .names = skeleton.names});
    if (!made.has_value()) {
        DREAM_LOG_ERROR("A model's skeleton can't be animated: {}", made.error().message);
        return nullptr;
    }
    Built built{.model = model, .skeleton = made.value(), .clips = {}};
    // Clips the build cooked in this module's form are read (ADR 0072); others are built here.
    const bool cooked = !model->cooked_clip_format.empty() &&
                        model->cooked_clip_format == m_system->cooked_format();
    for (const ModelClip& clip : model->clips) {
        core::Result<animation::ClipHandle> handle = core::Error{};
        if (cooked && !clip.cooked.empty()) {
            handle = m_system->create_cooked_clip(built.skeleton, clip.cooked);
            if (!handle.has_value()) {
                DREAM_LOG_WARNING("Clip '{}' as cooked can't be read, so it is built: {}",
                                  clip.name, handle.error().message);
            }
        }
        if (!handle.has_value()) {
            handle = m_system->create_clip(built.skeleton,
                                           animation::ClipDesc{.name = clip.name,
                                                               .duration = clip.duration,
                                                               .tracks = clip.tracks});
        }
        if (!handle.has_value()) {
            DREAM_LOG_ERROR("Clip '{}' can't be played: {}", clip.name, handle.error().message);
        }
        // An unusable clip keeps its place, invalid, so indices still match the model's.
        built.clips.push_back(handle.value_or(animation::ClipHandle{}));
    }

    // Each joint at rest in the model, from its parents down; parents can come in any order.
    const std::size_t count = skeleton.parents.size();
    built.rest_model.resize(count);
    std::vector<bool> placed(count, false);
    std::vector<std::size_t> chain;
    for (std::size_t joint = 0; joint < count; ++joint) {
        chain.clear();
        for (std::size_t at = joint; !placed[at];) {
            chain.push_back(at);
            const std::int32_t parent = skeleton.parents[at];
            if (parent < 0 || static_cast<std::size_t>(parent) >= count) {
                break;
            }
            at = static_cast<std::size_t>(parent);
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const animation::JointTransform& rest = skeleton.rest_pose[*it];
            const core::Mat4 local = core::transform(rest.translation, rest.rotation, rest.scale);
            const std::int32_t parent = skeleton.parents[*it];
            built.rest_model[*it] = parent >= 0 && static_cast<std::size_t>(parent) < count
                                        ? built.rest_model[static_cast<std::size_t>(parent)] * local
                                        : local;
            placed[*it] = true;
        }
    }
    // The axis of each joint's own that lies flattest at rest measures its turns about Y.
    built.flat_axis.resize(count);
    for (std::size_t joint = 0; joint < count; ++joint) {
        float flattest = std::numeric_limits<float>::max();
        for (const core::Vec3 axis : {core::Vec3{1.0f, 0.0f, 0.0f}, core::Vec3{0.0f, 1.0f, 0.0f},
                                      core::Vec3{0.0f, 0.0f, 1.0f}}) {
            const core::Vec3 direction =
                core::normalized(core::transform_direction(built.rest_model[joint], axis));
            if (std::abs(direction.y) < flattest) {
                flattest = std::abs(direction.y);
                built.flat_axis[joint] = axis;
            }
        }
    }
    // Each clip's root: the joint nearest the top of the skeleton that it moves.
    for (const ModelClip& clip : model->clips) {
        std::int32_t root = -1;
        std::size_t root_depth = std::numeric_limits<std::size_t>::max();
        for (std::size_t joint = 0; joint < clip.tracks.size() && joint < count; ++joint) {
            const animation::JointTrack& track = clip.tracks[joint];
            if (track.translations.empty() && track.rotations.empty()) {
                continue;
            }
            std::size_t depth = 0;
            for (std::int32_t parent = skeleton.parents[joint];
                 parent >= 0 && static_cast<std::size_t>(parent) < count && depth <= count;
                 parent = skeleton.parents[static_cast<std::size_t>(parent)]) {
                ++depth;
            }
            if (depth < root_depth) {
                root_depth = depth;
                root = static_cast<std::int32_t>(joint);
            }
        }
        built.clip_root.push_back(root);
    }
    return &m_built.emplace(model.get(), std::move(built)).first->second;
}

Animation::Motion Animation::clip_motion(const Built& built, const ModelClip& clip,
                                         std::int32_t joint, float time, float step, bool loop) {
    Motion total;
    if (joint < 0 || step == 0.0f || clip.duration <= 0.0f ||
        static_cast<std::size_t>(joint) >= clip.tracks.size()) {
        return total;
    }
    const auto index = static_cast<std::size_t>(joint);
    const ModelSkeleton& skeleton = built.model->skeleton;
    const animation::JointTrack& track = clip.tracks[index];
    const animation::JointTransform& rest = skeleton.rest_pose[index];
    const std::int32_t parent_index = skeleton.parents[index];
    const core::Mat4 parent = parent_index >= 0
                                  ? built.rest_model[static_cast<std::size_t>(parent_index)]
                                  : core::Mat4{};
    const core::Vec3 axis = built.flat_axis[index];
    const float rest_heading =
        heading(core::transform_direction(built.rest_model[index], axis));

    // From `from` to `to`, within the clip: the move as the character faced at `from`, which the
    // pose keeps facing as at rest, and the turn.
    const auto piece = [&](float from, float to) {
        const core::Vec3 start = core::transform_point(
            parent, sample(track.translations, rest.translation, from, mix_positions));
        const core::Vec3 end = core::transform_point(
            parent, sample(track.translations, rest.translation, to, mix_positions));
        const float start_heading = heading(core::transform_direction(
            parent, core::rotate(sample(track.rotations, rest.rotation, from, mix_rotations), axis)));
        const float end_heading = heading(core::transform_direction(
            parent, core::rotate(sample(track.rotations, rest.rotation, to, mix_rotations), axis)));
        const core::Vec3 moved = turned_about_up(
            core::Vec3{end.x - start.x, 0.0f, end.z - start.z}, -(start_heading - rest_heading));
        total.moved += turned_about_up(moved, total.turned);
        total.turned += wrapped_angle(end_heading - start_heading);
    };

    const float duration = clip.duration;
    if (!loop) {
        piece(time, std::clamp(time + step, 0.0f, duration));
        return total;
    }
    // A looping clip plays to its end and on from its start, as often as the step takes it.
    float at = time;
    float left = step;
    for (int laps = 0; laps < 64 && left != 0.0f; ++laps) {
        if (left > 0.0f) {
            const float room = duration - at;
            if (left <= room) {
                piece(at, at + left);
                break;
            }
            piece(at, duration);
            left -= room;
            at = 0.0f;
        } else {
            const float room = at;
            if (-left <= room) {
                piece(at, at + left);
                break;
            }
            piece(at, 0.0f);
            left += room;
            at = duration;
        }
    }
    return total;
}

void Animation::hold_root(Built& built, std::int32_t joint, std::span<core::Mat4> model_space) {
    const auto index = static_cast<std::size_t>(joint);
    if (joint < 0 || index >= model_space.size() || index >= built.rest_model.size()) {
        return;
    }
    const std::vector<std::int32_t>& parents = built.model->skeleton.parents;
    auto [found, made] = built.subtrees.try_emplace(joint);
    if (made) {
        for (std::size_t other = 0; other < parents.size(); ++other) {
            std::size_t at = other;
            for (std::size_t steps = 0; steps <= parents.size(); ++steps) {
                if (at == index) {
                    found->second.push_back(static_cast<std::uint32_t>(other));
                    break;
                }
                const std::int32_t parent = parents[at];
                if (parent < 0 || static_cast<std::size_t>(parent) >= parents.size()) {
                    break;
                }
                at = static_cast<std::size_t>(parent);
            }
        }
    }
    const core::Mat4& now = model_space[index];
    const core::Mat4& rest = built.rest_model[index];
    const core::Vec3 axis = built.flat_axis[index];
    const float turn = wrapped_angle(heading(core::transform_direction(now, axis)) -
                                     heading(core::transform_direction(rest, axis)));
    const core::Vec3 at = position_of(now);
    const core::Vec3 home = position_of(rest);
    // Back over its place at rest, facing as it did there; its height stays as posed.
    const core::Mat4 hold =
        core::translation(core::Vec3{home.x, 0.0f, home.z}) *
        core::rotation(core::quat_from_axis_angle(core::Vec3{0.0f, 1.0f, 0.0f}, -turn)) *
        core::translation(core::Vec3{-at.x, 0.0f, -at.z});
    for (const std::uint32_t moved : found->second) {
        model_space[moved] = hold * model_space[moved];
    }
}

void Animation::release(Live& live) {
    if (m_system != nullptr && live.player.is_valid()) {
        m_system->destroy_player(live.player);
    }
    live.player = {};
    release_instance(live);
}

void Animation::release_instance(Live& live) {
    if (m_graphs != nullptr && live.instance.is_valid()) {
        m_graphs->destroy_instance(live.instance);
    }
    live.instance = {};
    live.graph = nullptr;
    live.built_graph = nullptr;
}

std::int32_t Animation::root_of(const Built& built, const Animator& animator, std::size_t clip) {
    return animator.root_joint.empty() ? built.clip_root[clip]
                                       : joint_named(built.model->skeleton, animator.root_joint);
}

const Animation::BuiltGraph* Animation::build_graph(const Built& built,
                                                    const AnimationGraphAsset& graph) {
    const ModelAsset* const model = built.model.get();
    const auto [found, made] = m_built_graphs.try_emplace({model, graph.text});
    BuiltGraph& result = found->second;
    if (made) {
        std::vector<animation_graph::GraphClip> clips;
        for (const ModelClip& clip : model->clips) {
            clips.push_back({clip.name, clip.duration});
        }
        const auto handle = m_graphs->create_graph(graph.text, clips);
        if (!handle.has_value()) {
            // Kept without a graph, so it is logged once.
            DREAM_LOG_ERROR("An animation graph can't be played: {}", handle.error().message);
            return nullptr;
        }
        result.graph = handle.value();
        const ModelSkeleton& skeleton = model->skeleton;
        const std::size_t count = skeleton.parents.size();
        for (const animation_graph::GraphLayer& layer : m_graphs->layers(result.graph)) {
            std::vector<float> joints(count, layer.joints.empty() ? 1.0f : 0.0f);
            for (const std::string& name : layer.joints) {
                const std::int32_t top = joint_named(skeleton, name);
                if (top < 0) {
                    DREAM_LOG_ERROR("An animation graph's layer '{}' moves the joint '{}', which "
                                    "the model doesn't have",
                                    layer.name, name);
                    continue;
                }
                for (std::size_t joint = 0; joint < count; ++joint) {
                    auto at = static_cast<std::int32_t>(joint);
                    for (std::size_t steps = 0; at >= 0 && at != top && steps < count; ++steps) {
                        at = skeleton.parents[static_cast<std::size_t>(at)];
                    }
                    if (at == top) {
                        joints[joint] = 1.0f;
                    }
                }
            }
            result.joints.push_back(std::move(joints));
        }
        if (result.joints.size() > 1 && !m_system->supports_joint_weights()) {
            DREAM_LOG_WARNING("The animation module can't move some joints alone, so an animation "
                              "graph's layers move all of them");
        }
    }
    return result.graph.is_valid() ? &result : nullptr;
}

Animation::Playing Animation::play_graph(const Built& built, Live& live, Entity entity,
                                         Animator& animator, AnimatorGraph& graph, float step) {
    Playing playing;
    const std::vector<std::string> triggers = std::exchange(graph.triggers, {});
    if (m_graphs == nullptr || graph.graph == nullptr) {
        return playing;
    }
    // Started again when the file changes.
    if (live.graph != graph.graph.get() || live.graph_version != graph.graph.version()) {
        release_instance(live);
        live.built_graph = build_graph(built, *graph.graph);
        if (live.built_graph != nullptr) {
            live.instance = m_graphs->create_instance(live.built_graph->graph)
                                .value_or(animation_graph::InstanceHandle{});
        }
        live.graph = graph.graph.get();
        live.graph_version = graph.graph.version();
        live.warned = false;
    }
    const BuiltGraph* const made = live.built_graph;
    if (made == nullptr) {
        graph.states.clear();
        return playing;
    }

    const auto check = [&](bool known, std::string_view name) {
        if (!known && !live.warned) {
            DREAM_LOG_WARNING("Entity {}'s animation graph has no '{}' to set so",
                              entt::to_integral(entity), name);
            live.warned = true;
        }
    };
    for (const auto& [name, value] : graph.values) {
        check(m_graphs->set(live.instance, name, value), name);
    }
    for (const std::string& name : triggers) {
        check(m_graphs->trigger(live.instance, name), name);
    }
    m_graphs->update(live.instance, animator.playing ? step * animator.speed : 0.0f, m_plays);

    graph.states.resize(made->joints.size());
    for (std::size_t layer = 0; layer < graph.states.size(); ++layer) {
        if (const auto state = m_graphs->state(live.instance, static_cast<std::uint32_t>(layer))) {
            graph.states[layer].name = state->name;
            graph.states[layer].progress = state->progress;
            graph.states[layer].changing = state->changing;
        }
    }

    // Each layer takes its joints from those before it as far as it weighs, so from the last back,
    // each has what those after it leave.
    const std::size_t layers = made->joints.size();
    const std::size_t joints = built.model->skeleton.parents.size();
    m_joint_weights.resize(std::max(m_joint_weights.size(), layers));
    m_weight_left.assign(joints, 1.0f);
    for (std::size_t layer = layers; layer-- > 0;) {
        float weight = 0.0f;
        for (const animation_graph::Play& play : m_plays) {
            weight += play.layer == layer ? play.weight : 0.0f;
        }
        weight = std::min(weight, 1.0f);
        std::vector<float>& taken = m_joint_weights[layer];
        taken.resize(joints);
        for (std::size_t joint = 0; joint < joints; ++joint) {
            taken[joint] = made->joints[layer][joint] * m_weight_left[joint];
            m_weight_left[joint] *= 1.0f - made->joints[layer][joint] * weight;
        }
    }

    const ModelAsset& model = *built.model;
    for (const animation_graph::Play& play : m_plays) {
        const ModelClip& clip = model.clips[play.clip];
        m_layers.push_back(animation::Layer{
            .clip = built.clips[play.clip],
            .time = play.time,
            .weight = play.weight,
            .joints = layers > 1 ? std::span<const float>(m_joint_weights[play.layer])
                                 : std::span<const float>{},
        });
        m_shape_plays.push_back(
            {.clip = play.clip, .time = play.time, .weight = play.weight, .layer = play.layer});
        if (play.leads) {
            pass_events(clip, entity, play.from, play.step, play.loop, m_events);
        }
        // The first layer walks; those over it only gesture.
        if (play.layer == 0) {
            const std::int32_t root = root_of(built, animator, play.clip);
            if (playing.root < 0 || play.leads) {
                playing.root = root >= 0 ? root : playing.root;
            }
            if (animator.root_motion != RootMotion::Off) {
                const Motion motion =
                    clip_motion(built, clip, root, play.from, play.step, play.loop);
                playing.motion.moved += motion.moved * play.weight;
                playing.motion.turned += motion.turned * play.weight;
            }
        }
    }
    return playing;
}

void Animation::show_shapes(const ModelAsset& model, Animator& animator) const {
    const std::vector<ModelShapeKey>& keys = model.shapes.keys;
    animator.shape_weights.resize(keys.size());
    for (std::size_t key = 0; key < keys.size(); ++key) {
        const float rest = keys[key].weight;
        float shown = rest;
        const auto shown_by = [&](const ShapePlay& play) -> std::optional<float> {
            const std::vector<ShapeKeyTrack>& tracks = model.clips[play.clip].shape_tracks;
            const auto track =
                std::ranges::find(tracks, static_cast<std::uint32_t>(key), &ShapeKeyTrack::key);
            if (track == tracks.end()) {
                return std::nullopt;
            }
            return sample(track->keys, rest, play.time, [](float from, float to, float part) {
                return std::lerp(from, to, part);
            });
        };
        std::size_t layers = 0;
        for (const ShapePlay& play : m_shape_plays) {
            layers = std::max(layers, play.layer + 1);
        }
        for (std::size_t layer = 0; layer < layers; ++layer) {
            // In the first layer, a clip that doesn't move the key has it at rest. In those over
            // it, such a clip leaves it to the layers below.
            float total = 0.0f;
            float sum = 0.0f;
            for (const ShapePlay& play : m_shape_plays) {
                if (play.layer != layer) {
                    continue;
                }
                const std::optional<float> value = shown_by(play);
                if (value.has_value() || layer == 0) {
                    total += play.weight;
                    sum += play.weight * value.value_or(rest);
                }
            }
            if (layer == 0) {
                shown = total > 0.0f ? sum / total : rest;
            } else {
                shown = shown * (1.0f - std::min(total, 1.0f)) + sum / std::max(total, 1.0f);
            }
        }
        animator.shape_weights[key] = shown;
    }
}

void Animation::play_shapes(const ModelAsset& model, Entity entity, Animator& animator,
                            float step) {
    m_shape_plays.clear();
    const float moved = step * animator.speed;
    const std::optional<std::size_t> current = clip_index(model, animator.clip);
    if (current.has_value() && animator.playing) {
        pass_events(model.clips[*current], entity, animator.time, moved, animator.loop, m_events);
        animator.time = advance(animator.time, moved, model.clips[*current].duration, animator.loop,
                                animator.playing);
    }
    float weight = 1.0f;
    animator.fade_left = std::max(animator.fade_left - step, 0.0f);
    if (animator.fade_left > 0.0f && animator.fade_length > 0.0f) {
        if (const auto fading = clip_index(model, animator.fading_clip)) {
            bool plays = true;
            animator.fading_time = advance(animator.fading_time, moved,
                                           model.clips[*fading].duration, animator.loop, plays);
            weight = 1.0f - animator.fade_left / animator.fade_length;
            m_shape_plays.push_back(
                {.clip = *fading, .time = animator.fading_time, .weight = 1.0f - weight});
        }
    } else {
        animator.fading_clip.clear();
    }
    if (current.has_value()) {
        m_shape_plays.push_back({.clip = *current, .time = animator.time, .weight = weight});
    }
    show_shapes(model, animator);
}

void Animation::move_attached(Registry& registry) {
    for (const auto [entity, attached, parent, transform] :
         registry.view<AttachedToJoint, const Parent, Transform>().each()) {
        const auto held = m_held.find(parent.entity);
        if (attached.failed || held == m_held.end() || held->second.model == nullptr) {
            continue;
        }
        const std::int32_t joint = joint_named(held->second.model->skeleton, attached.joint);
        if (joint < 0) {
            DREAM_LOG_ERROR("Entity {} is attached to the joint '{}', which its parent's model "
                            "doesn't have",
                            entt::to_integral(entity), attached.joint);
            attached.failed = true;
            continue;
        }
        const core::Mat4& at = held->second.model_space[static_cast<std::size_t>(joint)];
        // Without the joint's scale, which is often a unit's, such as centimeters.
        const core::Quat turn = core::rotation_of(at);
        transform.position = position_of(at) + core::rotate(turn, attached.position);
        transform.rotation = core::normalized(turn * attached.rotation);
    }
}

void Animation::add_adjuster(const std::shared_ptr<PoseAdjuster>& adjuster) {
    std::erase_if(m_adjusters, [](const auto& kept) { return kept.expired(); });
    m_adjusters.emplace_back(adjuster);
}

void Animation::update(World& world, double seconds) {
    m_events.clear();
    if (m_system == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Animation");
    ++m_update;
    const auto step = static_cast<float>(seconds);
    Registry& registry = world.registry();
    m_held.clear();
    for (const auto [entity, attached, parent] :
         registry.view<const AttachedToJoint, const Parent>().each()) {
        m_held.try_emplace(parent.entity);
    }

    for (const auto [entity, animator, mesh] : registry.view<Animator, const MeshRenderer>().each()) {
        if (mesh.model == nullptr) {
            continue;
        }
        const ModelAsset& model = *mesh.model;
        if (model.skeleton.parents.empty()) {
            if (!model.shapes.keys.empty()) {
                play_shapes(model, entity, animator, step);
            }
            continue;
        }
        Built* const built = build(mesh.model);
        if (built == nullptr) {
            continue;
        }

        // The entity's player, made again if its model changed.
        Live& live = m_live[{world.id(), static_cast<std::uint32_t>(entt::to_integral(entity))}];
        if (live.model != &model) {
            release(live);
            live.model = &model;
        }
        if (!live.player.is_valid()) {
            live.player = m_system->create_player(built->skeleton).value_or(animation::PlayerHandle{});
        }
        live.seen = m_update;

        // Time moves on, for the clip and for the one fading out, and with it each one's root.
        m_layers.clear();
        m_shape_plays.clear();
        const bool moves = animator.root_motion != RootMotion::Off;
        std::int32_t root = -1;
        Motion motion;
        AnimatorGraph* const graph = registry.try_get<AnimatorGraph>(entity);
        if (graph != nullptr) {
            const Playing playing = play_graph(*built, live, entity, animator, *graph, step);
            root = playing.root;
            motion = playing.motion;
        }
        const std::optional<std::size_t> current =
            graph != nullptr ? std::nullopt : clip_index(model, animator.clip);
        if (current.has_value()) {
            root = root_of(*built, animator, *current);
            if (animator.playing) {
                pass_events(model.clips[*current], entity, animator.time, step * animator.speed,
                            animator.loop, m_events);
                if (moves) {
                    motion = clip_motion(*built, model.clips[*current], root, animator.time,
                                         step * animator.speed, animator.loop);
                }
                animator.time = advance(animator.time, step * animator.speed,
                                        model.clips[*current].duration, animator.loop,
                                        animator.playing);
            }
        }
        float weight = 1.0f;
        if (graph == nullptr && animator.fade_left > 0.0f && animator.fade_length > 0.0f) {
            animator.fade_left = std::max(animator.fade_left - step, 0.0f);
            const float fading_weight = animator.fade_left / animator.fade_length;
            // A finished fade drops the last clip the same frame.
            if (animator.fade_left <= 0.0f) {
                animator.fading_clip.clear();
            } else if (const std::optional<std::size_t> fading =
                           clip_index(model, animator.fading_clip)) {
                const std::int32_t fading_root = root_of(*built, animator, *fading);
                if (root < 0) {
                    root = fading_root;
                }
                if (moves) {
                    const Motion fading_motion =
                        clip_motion(*built, model.clips[*fading], fading_root, animator.fading_time,
                                    step * animator.speed, animator.loop);
                    motion.moved = motion.moved * (1.0f - fading_weight) +
                                   fading_motion.moved * fading_weight;
                    motion.turned = motion.turned * (1.0f - fading_weight) +
                                    fading_motion.turned * fading_weight;
                }
                bool fading_plays = true;
                animator.fading_time = advance(animator.fading_time, step * animator.speed,
                                               model.clips[*fading].duration, animator.loop,
                                               fading_plays);
                m_layers.push_back(animation::Layer{.clip = built->clips[*fading],
                                                    .time = animator.fading_time,
                                                    .weight = fading_weight});
                m_shape_plays.push_back(
                    {.clip = *fading, .time = animator.fading_time, .weight = fading_weight});
                weight = 1.0f - fading_weight;
            }
        }
        if (current.has_value()) {
            m_layers.push_back(animation::Layer{
                .clip = built->clips[*current], .time = animator.time, .weight = weight});
            m_shape_plays.push_back({.clip = *current, .time = animator.time, .weight = weight});
        }
        if (!model.shapes.keys.empty()) {
            show_shapes(model, animator);
        }

        m_model_space.resize(model.skeleton.parents.size());
        m_system->pose(live.player, m_layers, m_model_space);
        animator.root_moved = {};
        animator.root_turned = 0.0f;
        if (moves && root >= 0) {
            hold_root(*built, root, m_model_space);
            if (Transform* const transform = registry.try_get<Transform>(entity)) {
                const core::Vec3 scaled{motion.moved.x * transform->scale.x,
                                        motion.moved.y * transform->scale.y,
                                        motion.moved.z * transform->scale.z};
                animator.root_moved = core::rotate(transform->rotation, scaled);
                animator.root_turned = motion.turned;
                if (animator.root_motion == RootMotion::Transform) {
                    transform->position += animator.root_moved;
                    transform->rotation = core::normalized(
                        transform->rotation *
                        core::quat_from_axis_angle(core::Vec3{0.0f, 1.0f, 0.0f}, motion.turned));
                }
            }
        }
        if (!m_adjusters.empty()) {
            Pose pose{.world = world,
                      .entity = entity,
                      .skeleton = model.skeleton,
                      .rest = built->rest_model,
                      .joints = m_model_space,
                      .seconds = step};
            for (const std::weak_ptr<PoseAdjuster>& kept : m_adjusters) {
                if (const std::shared_ptr<PoseAdjuster> adjuster = kept.lock()) {
                    adjuster->adjust(pose);
                }
            }
        }
        if (const auto held = m_held.find(entity); held != m_held.end()) {
            held->second.model = &model;
            held->second.model_space = m_model_space;
        }
        animator.skinning.resize(model.skins.size());
        for (std::size_t skin = 0; skin < model.skins.size(); ++skin) {
            skinning_matrices(model.skins[skin], m_model_space, animator.skinning[skin]);
        }
    }

    for (const std::weak_ptr<PoseAdjuster>& kept : m_adjusters) {
        if (const std::shared_ptr<PoseAdjuster> adjuster = kept.lock()) {
            adjuster->done(world);
        }
    }
    move_attached(registry);

    // Players of entities no longer animated in this world go, and those of destroyed worlds.
    m_worlds.note(world);
    for (auto it = m_live.begin(); it != m_live.end();) {
        const bool gone = it->first.first == world.id() ? it->second.seen != m_update
                                                        : m_worlds.destroyed(it->first.first);
        if (gone) {
            release(it->second);
            it = m_live.erase(it);
        } else {
            ++it;
        }
    }
    m_worlds.prune();
}

core::Result<void> Animation::play(World& world, Entity entity, std::string_view clip,
                                   float fade_seconds, bool loop) {
    Registry& registry = world.registry();
    const MeshRenderer* const mesh = registry.try_get<MeshRenderer>(entity);
    if (mesh == nullptr || mesh->model == nullptr || !clip_index(*mesh->model, clip).has_value()) {
        return core::Error{core::ErrorCode::NotFound,
                           std::format("The entity's model has no clip '{}'", clip)};
    }
    Animator& animator = registry.get_or_emplace<Animator>(entity);
    if (fade_seconds > 0.0f && !animator.clip.empty() && animator.clip != clip) {
        animator.fading_clip = animator.clip;
        animator.fading_time = animator.time;
        animator.fade_left = fade_seconds;
        animator.fade_length = fade_seconds;
    } else {
        animator.fade_left = 0.0f;
    }
    animator.clip = std::string(clip);
    animator.time = 0.0f;
    animator.loop = loop;
    animator.playing = true;
    return {};
}

std::vector<std::string_view> Animation::clip_names(const ModelAsset& model) {
    std::vector<std::string_view> names;
    for (const ModelClip& clip : model.clips) {
        names.push_back(clip.name);
    }
    return names;
}

float Animation::duration(const ModelAsset& model, std::string_view clip) {
    const std::optional<std::size_t> index = clip_index(model, clip);
    return index.has_value() ? model.clips[*index].duration : 0.0f;
}

} // namespace dream::runtime
