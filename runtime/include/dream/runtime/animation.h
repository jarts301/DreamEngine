#pragma once

#include "dream/animation/animation.h"
#include "dream/animation_graph/animation_graph.h"
#include "dream/core/math/matrix.h"
#include "dream/core/result.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/model.h"
#include "dream/runtime/world.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dream::runtime {

class App;

// What a clip's root joint moving over the ground does (ADR 0068).
enum class RootMotion : std::uint8_t {
    // Moves and turns the entity's Transform, so the clip carries the character on with its feet
    // where they were put down; the pose stays over the entity.
    Transform,
    // Stays over the entity too, but only reports the motion, in Animator::root_moved and
    // root_turned, for a game that moves the character itself, such as through a physics body.
    Delta,
    // Plays the clip as made: the pose walks away from the entity.
    Off,
};

// Plays one of its model's clips on an entity that has a MeshRenderer (ADR 0036). Animation::update
// moves it on and poses the model; the renderer draws the pose. Set `clip` and `time` directly, or
// use Animation::play for a smooth change from the last clip.
struct Animator {
    // The clip's name in the model, as its glTF file names it. Empty, or a name the model doesn't
    // have, leaves the model at rest.
    std::string clip;
    // In seconds since the clip started.
    float time = 0.0f;
    // How fast time passes for the clip: 1 as authored, 0 to hold a pose, negative to play back.
    float speed = 1.0f;
    // At the end, start again; otherwise stop on the last pose.
    bool loop = true;
    bool playing = true;

    // How the root joint's motion over the ground, its moves along X and Z and its turns about Y
    // in the model, is used. Its height stays in the pose, as for a jump.
    RootMotion root_motion = RootMotion::Transform;
    // The joint that carries the root motion. Empty takes, for each clip, the topmost joint it
    // moves: a "root" bone under the hips if the model has one, or else the hips.
    std::string root_joint;
    // How far the root moved and turned in the last update, in the space of the entity's parent
    // (the world, for an entity without one), set by Animation::update with any root motion.
    core::Vec3 root_moved;
    // In radians about the entity's up axis, positive turning toward its left.
    float root_turned = 0.0f;

    // While Animation::play fades from the last clip, set by it.
    std::string fading_clip;
    float fading_time = 0.0f;
    float fade_left = 0.0f;
    float fade_length = 0.0f;

    // Each of the model's skins' joint matrices, as posed by the last update: what the renderer
    // draws with. Animation fills them.
    std::vector<std::vector<core::Mat4>> skinning;
    // How much of each of the model's shape keys its clips show, for a Face (ADR 0198). Animation
    // fills it for a model that has any.
    std::vector<float> shape_weights;
};

// A graph file's text, for AnimatorGraph.
struct AnimationGraphAsset {
    std::string text;
};

// Lets a graph choose an entity's clips instead of its Animator's `clip` (ADR 0161): blended by
// numbers the game sets, such as its speed, changing state on what happens to it, and with layers
// of their own for some joints, such as an attack over walking legs. The entity needs an Animator
// too, whose speed, playing and root motion settings still count.
//
//     auto& graph = registry.get<AnimatorGraph>(hero);
//     graph.set("speed", core::length(character.velocity));
//     if (attacks) {
//         graph.trigger("attack");
//     }
struct AnimatorGraph {
    AssetRef<AnimationGraphAsset> graph;

    // Numbers, and flags as 0 or 1, by name, kept until set again.
    std::map<std::string, float, std::less<>> values;
    // What has happened since the last update.
    std::vector<std::string> triggers;

    void set(std::string_view name, float value) {
        if (const auto found = values.find(name); found != values.end()) {
            found->second = value;
        } else {
            values.emplace(std::string(name), value);
        }
    }
    void trigger(std::string_view name) {
        triggers.emplace_back(name);
    }

    // Set by Animation::update: what each of the graph's layers is doing.
    struct State {
        std::string name;
        // How much of it has played, from 0 to 1.
        float progress = 0.0f;
        // Whether the state before still shows.
        bool changing = false;
    };
    std::vector<State> states;

    [[nodiscard]] bool is_in(std::string_view state, std::size_t layer = 0) const {
        return layer < states.size() && states[layer].name == state;
    }
};

// Keeps an entity on a joint of its parent, such as a sword in a hand: Animation::update moves its
// Transform there. The parent needs an Animator. The entity keeps its own scale.
struct AttachedToJoint {
    std::string joint;
    // From the joint, in its own space.
    core::Vec3 position;
    core::Quat rotation;
    // Set by Animation::update if the parent has no such joint, after logging it.
    bool failed = false;
};

// Plays animators with the project's animation module, chosen by its `animation` list in
// dream.toml, such as `animation = ["ozz", "null"]` (ADR 0036). Games call update once per frame,
// before rendering:
//
//     on_start:   animation.initialize(app);
//     on_update:  animation.update(*world, time.delta_seconds);
//                 world->update_transforms();    // After, for root motion; before rendering.
//
// A skinned model without an Animator, or in a project without this, is drawn at rest. initialize
// lets scene files use the component "animator":
//
//     [entities.hero.animator]
//     clip = "walk"          # Optional; nothing plays without it.
//     speed = 1.0            # All optional.
//     loop = true
//     playing = true
//     time = 0.0
//     root_motion = "transform"   # Or "delta" or "off".
//     root_joint = ""             # Empty: the topmost joint each clip moves.
//
// and, if the project lists an `animation_graph` module too, a graph to choose the clips:
//
//     [entities.hero.animator_graph]
//     graph = "assets:/graphs/hero.graph.toml"
//
// and things held by a joint of the entity they hang under:
//
//     [entities.sword.attached]
//     joint = "hand_r"
//     position = [0.0, 0.1, 0.0]   # Optional, from the joint.
//     rotation = [0.0, 90.0, 0.0]
//
// docs/guides/animation.md explains how to make and use animated models.
// A clip's named moment, such as a footstep, that an animator passed (ADR 0069).
struct AnimationEvent {
    Entity entity = entt::null;
    std::string_view clip;
    std::string_view name;
    float time = 0.0f; // where it is in the clip, in seconds
};

// An entity's pose as its clips made it, for a PoseAdjuster.
struct Pose {
    World& world;
    Entity entity = k_no_entity;
    const ModelSkeleton& skeleton;
    // Each joint in the model's space: at rest, and now.
    std::span<const core::Mat4> rest;
    std::span<core::Mat4> joints;
    float seconds = 0.0f;
};

// Changes poses after the clips have made them and before they are drawn, such as feet that fit
// the ground (InverseKinematics) or a body that falls (Ragdolls).
class PoseAdjuster {
public:
    virtual ~PoseAdjuster() = default;
    // For each animator, each update, after its root motion.
    virtual void adjust(Pose& pose) = 0;
    // After the last of them each update, for one that keeps something for each entity.
    virtual void done(World& /*world*/) {}
};

class Animation {
public:
    Animation();
    ~Animation();

    Animation(const Animation&) = delete;
    Animation& operator=(const Animation&) = delete;

    // Creates the configured animation module. Game::on_start is the place for it, before any scene
    // with animators loads.
    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<animation::AnimationSystem> system);

    // Plays AnimatorGraphs with a given module. initialize(app) does it by itself with the one the
    // project lists.
    void set_graphs(std::unique_ptr<animation_graph::AnimationGraphs> graphs);

    // Has `adjuster` change every pose for as long as its owner keeps it, after those added before.
    void add_adjuster(const std::shared_ptr<PoseAdjuster>& adjuster);

    // Moves every animator of the world on by `seconds`, and poses its model.
    void update(World& world, double seconds);

    // The events the last update passed (ADR 0069), for each animator in the order it met them.
    // They come from the model's events file, "<model>.events.toml" beside it, and are those of
    // the clip playing: one fading out fires none, nor one paused. An update fires the moments
    // its step passed over, from the time it starts at up to before the one it stops at, or
    // down to after it when the clip plays backward, and a clip that runs out fires its last
    // moment too; a looping clip fires those on both sides of its wrap, but each at most once, however
    // long the step. Valid until the next update.
    [[nodiscard]] std::span<const AnimationEvent> events() const noexcept {
        return m_events;
    }

    // Starts `clip` on the entity's Animator, adding one if it has none, from its start. The last
    // clip fades out over `fade_seconds` while this one fades in; 0 changes at once. Fails if the
    // entity has no model with that clip.
    [[nodiscard]] core::Result<void> play(World& world, Entity entity, std::string_view clip,
                                          float fade_seconds = 0.2f, bool loop = true);

    // The names of a model's clips, in its file's order.
    [[nodiscard]] static std::vector<std::string_view> clip_names(const ModelAsset& model);

    // How long a model's clip lasts, in seconds, or 0 if it has no such clip.
    [[nodiscard]] static float duration(const ModelAsset& model, std::string_view clip);

    // Null until initialized.
    [[nodiscard]] animation::AnimationSystem* system() noexcept {
        return m_system.get();
    }

private:
    // A model's skeleton and clips, as the module built them.
    struct Built {
        // Keeps the model alive while its handles are.
        AssetRef<ModelAsset> model;
        animation::SkeletonHandle skeleton;
        std::vector<animation::ClipHandle> clips;
        // For root motion: each clip's topmost moved joint, or -1 for none; each joint at rest in
        // the model, and the axis of its own that lies flattest there, by which its turns are
        // measured; and the joints under each root-motion joint, itself included, as asked for.
        std::vector<std::int32_t> clip_root;
        std::vector<core::Mat4> rest_model;
        std::vector<core::Vec3> flat_axis;
        std::unordered_map<std::int32_t, std::vector<std::uint32_t>> subtrees;
    };
    // The root's motion over part of a clip, or several parts or clips together.
    struct Motion {
        // In the model's space, as the character faced at the start.
        core::Vec3 moved;
        float turned = 0.0f;
    };
    // One animated entity's player, kept while it is seen each update.
    struct BuiltGraph;
    struct Live {
        animation::PlayerHandle player;
        const ModelAsset* model = nullptr;
        std::uint64_t seen = 0;
        // With an AnimatorGraph: what it plays, and the file's version it was made from.
        animation_graph::InstanceHandle instance;
        const AnimationGraphAsset* graph = nullptr;
        std::uint32_t graph_version = 0;
        // Null if the graph can't be played.
        const BuiltGraph* built_graph = nullptr;
        // Whether a wrong name was logged already.
        bool warned = false;
    };
    // A graph made for one model's clips.
    struct BuiltGraph {
        animation_graph::GraphHandle graph;
        // For each layer, 1 for each joint it moves and 0 for the others.
        std::vector<std::vector<float>> joints;
    };
    // What an entity's clips do this frame, besides the layers to pose.
    struct Playing {
        std::int32_t root = -1;
        Motion motion;
    };

    [[nodiscard]] Built* build(const AssetRef<ModelAsset>& model);
    void release(Live& live);
    void release_instance(Live& live);
    [[nodiscard]] const BuiltGraph* build_graph(const Built& built,
                                                const AnimationGraphAsset& graph);
    // Moves an entity's graph on, and adds what it plays to m_layers.
    [[nodiscard]] Playing play_graph(const Built& built, Live& live, Entity entity,
                                     Animator& animator, AnimatorGraph& graph, float step);
    [[nodiscard]] static std::int32_t root_of(const Built& built, const Animator& animator,
                                              std::size_t clip);
    // Gives an animator what the clips in m_shape_plays show of its model's shape keys.
    void show_shapes(const ModelAsset& model, Animator& animator) const;
    // Plays a model whose clips only show shape keys, as it has no joints.
    void play_shapes(const ModelAsset& model, Entity entity, Animator& animator, float step);
    // Moves what hangs on joints to where they are.
    void move_attached(Registry& registry);
    // The root's motion while a clip plays on from `time` by `step` seconds of its own.
    [[nodiscard]] static Motion clip_motion(const Built& built, const ModelClip& clip,
                                            std::int32_t joint, float time, float step, bool loop);
    // Takes the root joint's motion over the ground out of a pose, leaving it where it was at rest.
    static void hold_root(Built& built, std::int32_t joint, std::span<core::Mat4> model_space);

    std::unique_ptr<animation::AnimationSystem> m_system;
    std::unordered_map<const ModelAsset*, Built> m_built;
    // By World::id and entity.
    std::map<std::pair<std::uint64_t, std::uint32_t>, Live> m_live;
    WorldLifetimes m_worlds;
    std::uint64_t m_update = 0;
    std::unique_ptr<animation_graph::AnimationGraphs> m_graphs;
    // By model and by the graph file's text.
    std::map<std::pair<const ModelAsset*, std::string>, BuiltGraph> m_built_graphs;
    std::vector<animation_graph::Play> m_plays;
    // For the entity being posed: how much of each graph layer each joint takes.
    std::vector<std::vector<float>> m_joint_weights;
    std::vector<float> m_weight_left;
    // The poses of entities that hold others by a joint.
    struct Held {
        const ModelAsset* model = nullptr;
        std::vector<core::Mat4> model_space;
    };
    std::map<Entity, Held> m_held;
    std::vector<animation::Layer> m_layers;
    // The same for shape keys.
    struct ShapePlay {
        std::size_t clip = 0;
        float time = 0.0f;
        float weight = 1.0f;
        // Of an animation graph's, whose later ones go over the earlier.
        std::size_t layer = 0;
    };
    std::vector<ShapePlay> m_shape_plays;
    std::vector<std::weak_ptr<PoseAdjuster>> m_adjusters;
    std::vector<core::Mat4> m_model_space;
    std::vector<AnimationEvent> m_events;
};

} // namespace dream::runtime
