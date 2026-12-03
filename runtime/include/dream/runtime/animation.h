#pragma once

#include "dream/animation/animation.h"
#include "dream/core/math/matrix.h"
#include "dream/core/result.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/model.h"
#include "dream/runtime/world.h"

#include <cstdint>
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
// docs/guides/animation.md explains how to make and use animated models.
// A clip's named moment, such as a footstep, that an animator passed (ADR 0069).
struct AnimationEvent {
    Entity entity = entt::null;
    std::string_view clip;
    std::string_view name;
    float time = 0.0f; // where it is in the clip, in seconds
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
    struct Live {
        animation::PlayerHandle player;
        const ModelAsset* model = nullptr;
        std::uint64_t seen = 0;
    };

    [[nodiscard]] Built* build(const AssetRef<ModelAsset>& model);
    void release(Live& live);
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
    std::vector<animation::Layer> m_layers;
    std::vector<core::Mat4> m_model_space;
    std::vector<AnimationEvent> m_events;
};

} // namespace dream::runtime
