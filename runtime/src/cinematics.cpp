#include "dream/runtime/cinematics.h"

#include "dream/core/log.h"
#include "dream/core/math/matrix.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/conversation.h"
#include "dream/runtime/faces.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace dream::runtime {
namespace {

using core::Quat;
using core::Vec3;

// In which sounds that go on are gone after the end.
constexpr float k_sound_fade = 0.3f;
// In which people go back to how they were animated.
constexpr float k_clip_fade = 0.3f;

core::Result<CinematicAsset> load_cinematic(AssetLoadContext& context) {
    const auto file = context.files.read(context.path);
    if (!file.has_value()) {
        return file.error();
    }
    const auto* const text = reinterpret_cast<const char*>(file.value().data());
    return CinematicAsset{std::string(text, file.value().size())};
}

Vec3 mix(Vec3 from, Vec3 to, float weight) {
    return from + (to - from) * weight;
}

// As a camera turns to look along `way`, its up axis as upright as can be.
Quat looking(Vec3 way) {
    const float flat = std::hypot(way.x, way.z);
    const Quat turn = core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, std::atan2(-way.x, -way.z));
    const Quat tilt = core::quat_from_axis_angle({1.0f, 0.0f, 0.0f}, std::atan2(way.y, flat));
    return turn * tilt;
}

// Where it is now, also when the world's transforms aren't up to date yet.
Vec3 place_of(const Registry& registry, Entity entity) {
    const Parent* const parent = registry.try_get<Parent>(entity);
    if (parent == nullptr || parent->entity == k_no_entity) {
        return registry.get<Transform>(entity).position;
    }
    return core::transform_point(registry.get<WorldTransform>(entity).matrix, Vec3{});
}

} // namespace

struct Cinematics::Loaded {
    std::string path;
    AssetRef<CinematicAsset> asset;
    std::uint32_t version = 0;
    cinematics::CinematicHandle handle;
    std::map<std::string, AssetRef<SoundAsset>, std::less<>> sounds;
};

// Carries out what the module decides, for one update.
class Cinematics::Actors final : public cinematics::Stage {
public:
    Actors(Cinematics& of, World& world, float seconds, bool skips)
        : m_of(of), m_cinematic(*of.m_playing), m_world(world), m_registry(world.registry()),
          m_seconds(seconds), m_skips(skips) {}

    void frame(const cinematics::Framing& framing) override {
        const Entity camera = m_of.m_camera;
        if (camera == k_no_entity) {
            return;
        }
        CameraState shown = seen(framing.view);
        if (framing.before.has_value()) {
            shown = between(seen(*framing.before), shown, framing.weight);
        }
        if (framing.share < 1.0f) {
            CameraState own = m_of.m_own;
            if (own.target.has_value()) {
                own.rotation = looking(*own.target - own.position);
                own.target.reset();
            }
            shown = between(own, shown, framing.share);
        }
        write(m_registry, camera, shown);
        m_of.m_written = shown;
        framed = true;
    }

    void place(std::string_view name, const cinematics::Placement& placement) override {
        const Entity entity = find(name);
        if (entity == k_no_entity) {
            return;
        }
        const Transform& now = m_registry.get<Transform>(entity);
        if (placement.begins) {
            m_of.m_came_from[entity] = Placed{now.position, now.rotation};
        }
        const Placed from = m_of.m_came_from[entity];
        Placed to{now.position, now.rotation};
        if (placement.position.has_value()) {
            to.position = mix(from.position, *placement.position, placement.weight);
        }
        if (placement.rotation_degrees.has_value()) {
            to.rotation =
                core::slerp(from.rotation, quat_from_euler_degrees(*placement.rotation_degrees),
                            placement.weight);
        }
        Transform& transform = m_registry.get<Transform>(entity);
        transform.position = to.position;
        transform.rotation = to.rotation;
        if (m_of.m_uses.physics != nullptr) {
            m_of.m_uses.physics->teleport(entity, to.position, to.rotation);
        }
        // Its clips don't carry it on as well.
        if (Animator* const animator = m_registry.try_get<Animator>(entity);
            animator != nullptr && animator->root_motion == RootMotion::Transform) {
            lend(entity);
            animator->root_motion = RootMotion::Delta;
        }
    }

    void clip(const cinematics::Clip& clip, float since) override {
        const Entity entity = find(clip.entity);
        if (entity == k_no_entity) {
            return;
        }
        const MeshRenderer* const mesh = m_registry.try_get<MeshRenderer>(entity);
        const auto clips = mesh != nullptr && mesh->model != nullptr
                               ? Animation::clip_names(*mesh->model)
                               : std::vector<std::string_view>{};
        if (std::ranges::find(clips, clip.clip) == clips.end()) {
            missing(std::format("'{}' has no clip '{}'", clip.entity, clip.clip));
            return;
        }
        Lent& lent = lend(entity);
        lent.stays = clip.stays;
        m_registry.remove<AnimatorGraph>(entity);
        Animator& animator = m_registry.get<Animator>(entity);
        fade_to(animator, clip.clip, clip.fade_seconds);
        animator.loop = clip.loop;
        animator.speed = clip.speed;
        // Animation::update moves it on by this frame's seconds.
        float time = std::max(since - m_seconds, 0.0f) * std::abs(clip.speed);
        const float length = Animation::duration(*mesh->model, clip.clip);
        if (length > 0.0f) {
            time = clip.loop ? std::fmod(time, length) : std::min(time, length);
        }
        animator.time = clip.speed < 0.0f ? length - time : time;
    }

    void light(std::string_view name, const cinematics::Light& light) override {
        const Entity entity = find(name);
        if (entity == k_no_entity) {
            return;
        }
        bool any = false;
        const auto change = [&](auto* const shines) {
            if (shines != nullptr) {
                any = true;
                shines->intensity = light.intensity.value_or(shines->intensity);
                shines->color = light.color.value_or(shines->color);
            }
        };
        change(m_registry.try_get<PointLight>(entity));
        change(m_registry.try_get<SpotLight>(entity));
        change(m_registry.try_get<DirectionalLight>(entity));
        if (!any) {
            missing(std::format("'{}' has no light", name));
        }
    }

    void face(std::string_view name, std::string_view key, float weight) override {
        const Entity entity = find(name);
        if (entity == k_no_entity) {
            return;
        }
        Face* const face = m_registry.try_get<Face>(entity);
        if (face == nullptr) {
            missing(std::format("'{}' has no face", name));
            return;
        }
        const auto before = face->shows.find(key);
        m_of.m_faces.try_emplace({entity, std::string(key)}, before != face->shows.end()
                                                                 ? std::optional(before->second)
                                                                 : std::nullopt);
        face->show(key, weight);
    }

    void sound(const cinematics::Sound& sound) override {
        Audio* const audio = m_of.m_uses.audio;
        const auto found = m_cinematic.sounds.find(sound.sound);
        if (audio == nullptr || found == m_cinematic.sounds.end()) {
            return;
        }
        audio::PlayDesc desc{.volume = sound.volume, .looping = sound.loop};
        if (!sound.group.empty()) {
            desc.group = audio->group(sound.group);
        }
        audio::VoiceHandle voice;
        if (sound.entity.empty()) {
            voice = audio->play(found->second, desc);
        } else if (const Entity entity = find(sound.entity); entity != k_no_entity) {
            voice = audio->play_at(found->second, place_of(m_registry, entity), desc);
        }
        if (voice.is_valid() && sound.loop) {
            m_of.m_looping.push_back(voice);
        } else if (voice.is_valid()) {
            m_of.m_voices.push_back(voice);
        }
    }

    void event(std::string_view name) override {
        m_of.m_events.emplace_back(name);
    }

    void value(std::string_view name, float value) override {
        m_of.m_values.insert_or_assign(std::string(name), value);
    }

    bool talk(std::string_view place) override {
        Conversation* const talk = m_of.m_uses.conversation;
        if (talk == nullptr) {
            missing("no conversation was given to Cinematics");
            return true;
        }
        if (!place.empty()) {
            if (const auto started = talk->start(place); !started.has_value()) {
                DREAM_LOG_ERROR("{}: {}", m_cinematic.path, started.error().message);
            }
            m_of.m_turn = talk->turn();
            return true;
        }
        // The player has gone on by themself: this line is there already, or was.
        if (talk->turn() > m_of.m_turn) {
            ++m_of.m_turn;
            return true;
        }
        if (talk->is_talking()) {
            if (!talk->is_all_shown()) {
                talk->advance(); // Shows the rest, and maybe choices.
            }
            if (!talk->choices().empty()) {
                return false;
            }
            talk->advance();
        }
        m_of.m_turn = talk->turn();
        return true;
    }

    bool is_waiting(cinematics::Until until) override {
        Conversation* const talk = m_of.m_uses.conversation;
        if (talk == nullptr) {
            return false;
        }
        // What the player would do, as far as it takes no answer.
        while (m_skips && talk->is_talking() && talk->choices().empty() &&
               (until == cinematics::Until::End || talk->turn() == m_of.m_turn)) {
            talk->advance();
        }
        return talk->is_talking() &&
               (until == cinematics::Until::End || talk->turn() == m_of.m_turn);
    }

    static CameraState read(const Registry& registry, Entity camera) {
        const Transform& transform = registry.get<Transform>(camera);
        const Camera& lens = registry.get<Camera>(camera);
        return {transform.position, transform.rotation, lens.target, lens.vertical_fov_degrees};
    }
    static void write(Registry& registry, Entity camera, const CameraState& state) {
        Transform& transform = registry.get<Transform>(camera);
        transform.position = state.position;
        transform.rotation = state.rotation;
        Camera& lens = registry.get<Camera>(camera);
        lens.target = state.target;
        lens.vertical_fov_degrees = state.fov;
    }
    static void fade_to(Animator& animator, std::string_view clip, float seconds) {
        animator.fade_left = 0.0f;
        if (seconds > 0.0f && !animator.clip.empty() && animator.clip != clip) {
            animator.fading_clip = animator.clip;
            animator.fading_time = animator.time;
            animator.fade_left = seconds;
            animator.fade_length = seconds;
        }
        animator.clip = std::string(clip);
        animator.playing = true;
    }

    // Whether the camera is the cinematic's this update.
    bool framed = false;

private:
    [[nodiscard]] Entity find(std::string_view name) {
        const Entity entity = m_world.find(name);
        if (entity == k_no_entity) {
            missing(std::format("the scene has no entity '{}'", name));
        }
        return entity;
    }

    void missing(std::string what) {
        if (!m_of.m_missing.contains(what)) {
            DREAM_LOG_WARNING("{}: {}", m_cinematic.path, what);
            m_of.m_missing.insert(std::move(what));
        }
    }

    // Keeps how it was animated, the first time.
    Lent& lend(Entity entity) {
        const auto [found, first] = m_of.m_lent.try_emplace(entity);
        if (first) {
            if (const auto* const graph = m_registry.try_get<AnimatorGraph>(entity)) {
                found->second.graph = *graph;
            }
            if (const auto* const animator = m_registry.try_get<Animator>(entity)) {
                found->second.animator = *animator;
            } else {
                m_registry.emplace<Animator>(entity);
            }
        }
        return found->second;
    }

    [[nodiscard]] CameraState seen(const cinematics::View& view) {
        const auto from = [&](std::string_view name) {
            const Entity entity = name.empty() ? k_no_entity : find(name);
            return entity == k_no_entity ? Vec3{} : place_of(m_registry, entity);
        };
        const Vec3 position = from(view.follow) + view.position;
        const Vec3 target = from(view.look_at) + view.target;
        const Quat roll =
            core::quat_from_axis_angle({0.0f, 0.0f, 1.0f}, core::radians(-view.roll_degrees));
        return {position, looking(target - position) * roll, std::nullopt,
                view.vertical_fov_degrees};
    }
    static CameraState between(const CameraState& from, const CameraState& to, float weight) {
        return {mix(from.position, to.position, weight),
                core::slerp(from.rotation, to.rotation, weight), std::nullopt,
                std::lerp(from.fov, to.fov, weight)};
    }

    Cinematics& m_of;
    // A story may have the game play another meanwhile.
    Loaded& m_cinematic;
    World& m_world;
    Registry& m_registry;
    float m_seconds;
    bool m_skips;
};

Cinematics::Cinematics() = default;
Cinematics::~Cinematics() = default;

core::Result<void> Cinematics::initialize(App& app, const Uses& uses) {
    core::Result<std::unique_ptr<cinematics::Cinematics>> module =
        app.create_module<cinematics::Cinematics>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, uses, std::move(module).value());
}

core::Result<void> Cinematics::initialize(App& app, const Uses& uses,
                                          std::unique_ptr<cinematics::Cinematics> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Cinematics needs a module"};
    }
    m_playing = nullptr;
    m_loaded.clear();
    m_app = &app;
    m_uses = uses;
    m_module = std::move(module);
    app.assets().register_loader<CinematicAsset>(&load_cinematic);
    return {};
}

core::Result<void> Cinematics::read(Loaded& cinematic) {
    cinematic.version = cinematic.asset.version();
    const auto made = m_module->create_cinematic(cinematic.asset->text);
    if (!made.has_value()) {
        return core::Error{made.error().code,
                           std::format("'{}': {}", cinematic.path, made.error().message)};
    }
    std::map<std::string, AssetRef<SoundAsset>, std::less<>> sounds;
    if (m_uses.audio != nullptr) {
        for (const std::string& path : m_module->sounds(made.value())) {
            core::Result<AssetRef<SoundAsset>> sound = m_app->assets().load<SoundAsset>(path);
            if (!sound.has_value()) {
                m_module->destroy_cinematic(made.value());
                return core::Error{sound.error().code,
                                   std::format("'{}': {}", cinematic.path, sound.error().message)};
            }
            sounds.emplace(path, std::move(sound).value());
        }
    }
    m_module->destroy_cinematic(cinematic.handle);
    cinematic.handle = made.value();
    cinematic.sounds = std::move(sounds);
    return {};
}

core::Result<Cinematics::Loaded*> Cinematics::loaded(std::string_view path) {
    if (m_module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Cinematics isn't initialized"};
    }
    if (const auto found = m_loaded.find(path); found != m_loaded.end()) {
        return found->second.get();
    }
    auto asset = m_app->assets().load<CinematicAsset>(path);
    if (!asset.has_value()) {
        return asset.error();
    }
    auto made = std::make_unique<Loaded>();
    made->path = std::string(path);
    made->asset = std::move(asset).value();
    if (const auto done = read(*made); !done.has_value()) {
        return done.error();
    }
    return m_loaded.emplace(made->path, std::move(made)).first->second.get();
}

core::Result<void> Cinematics::load(std::string_view path) {
    const auto found = loaded(path);
    return found.has_value() ? core::Result<void>{} : core::Result<void>{found.error()};
}

core::Result<void> Cinematics::play(std::string_view path) {
    const auto found = loaded(path);
    if (!found.has_value()) {
        return found.error();
    }
    m_playing = found.value();
    m_begins = true;
    m_skips = false;
    m_stops = false;
    return {};
}

void Cinematics::skip() noexcept {
    m_skips = m_playing != nullptr;
}

void Cinematics::stop() noexcept {
    m_stops = m_playing != nullptr;
}

float Cinematics::time() const noexcept {
    return m_playing != nullptr && !m_begins ? m_module->time() : 0.0f;
}

float Cinematics::length() const noexcept {
    return m_playing != nullptr ? m_module->length(m_playing->handle) : 0.0f;
}

float Cinematics::value(std::string_view name, float otherwise) const {
    const auto found = m_values.find(name);
    return found != m_values.end() ? found->second : otherwise;
}

void Cinematics::update(World& world, float seconds) {
    m_events.clear();
    if (m_playing == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Cinematics");
    if (m_playing->asset.version() != m_playing->version) {
        if (const auto done = read(*m_playing); done.has_value()) {
            m_begins = true;
        } else {
            DREAM_LOG_ERROR("Cinematics: {}", done.error().message); // It goes on as it was.
        }
    }
    if (m_world != world.id()) {
        // Nothing of another world is left to give back.
        m_camera = k_no_entity;
        m_written.reset();
        m_came_from.clear();
        m_lent.clear();
        m_faces.clear();
        if (!m_begins && m_world != 0) {
            m_stops = true;
        }
        m_world = world.id();
    }
    if (std::exchange(m_stops, false)) {
        m_module->stop();
        finish(world);
        return;
    }
    if (std::exchange(m_begins, false)) {
        // One that played before gives back what it had, and its first frame is its first moment.
        Loaded* const next = m_playing;
        finish(world);
        m_playing = next;
        m_module->play(next->handle);
        seconds = 0.0f;
    }

    // What the game did to its camera since.
    Registry& registry = world.registry();
    const Entity camera = active_camera(world);
    if (camera != m_camera) {
        give_camera_back(world);
        m_camera = camera;
    }
    if (camera != k_no_entity) {
        const CameraState now = Actors::read(registry, camera);
        if (!m_written.has_value() || now != *m_written) {
            m_own = now;
        }
    }

    const bool skips = std::exchange(m_skips, false);
    Actors actors(*this, world, seconds, skips);
    if (skips) {
        m_module->skip(actors);
    } else {
        m_module->update(seconds, actors);
    }
    if (skips && m_uses.audio != nullptr) {
        for (const audio::VoiceHandle voice : std::exchange(m_voices, {})) {
            m_uses.audio->stop(voice);
        }
    }
    if (!m_module->is_playing() && !m_begins) {
        finish(world);
    } else if (!actors.framed) {
        give_camera_back(world);
    }
}

void Cinematics::give_camera_back(World& world) {
    if (m_written.has_value() && world.registry().valid(m_camera) &&
        world.registry().all_of<Transform, Camera>(m_camera)) {
        Actors::write(world.registry(), m_camera, m_own);
    }
    m_written.reset();
}

void Cinematics::finish(World& world) {
    give_camera_back(world);
    m_camera = k_no_entity;
    m_came_from.clear();

    Registry& registry = world.registry();
    for (auto& [entity, lent] : std::exchange(m_lent, {})) {
        if (!registry.valid(entity)) {
            continue;
        }
        Animator* const animator = registry.try_get<Animator>(entity);
        if (animator != nullptr && lent.animator.has_value()) {
            animator->root_motion = lent.animator->root_motion;
        }
        if (lent.graph.has_value()) {
            // Unless the game gave it another.
            if (!registry.all_of<AnimatorGraph>(entity)) {
                registry.emplace<AnimatorGraph>(entity, *std::move(lent.graph));
                if (animator != nullptr && lent.animator.has_value()) {
                    animator->speed = lent.animator->speed;
                    animator->playing = lent.animator->playing;
                }
            }
        } else if (animator != nullptr && !lent.stays && lent.animator.has_value() &&
                   animator->clip != lent.animator->clip) {
            Actors::fade_to(*animator, lent.animator->clip, k_clip_fade);
            animator->time = lent.animator->time;
            animator->speed = lent.animator->speed;
            animator->loop = lent.animator->loop;
            animator->playing = lent.animator->playing;
        }
    }

    for (const auto& [shown, before] : std::exchange(m_faces, {})) {
        Face* const face =
            registry.valid(shown.first) ? registry.try_get<Face>(shown.first) : nullptr;
        if (face != nullptr && before.has_value()) {
            face->show(shown.second, *before);
        } else if (face != nullptr) {
            face->hide(shown.second);
        }
    }

    if (m_uses.audio != nullptr) {
        audio::AudioDevice* const device = m_uses.audio->device();
        for (const audio::VoiceHandle voice : std::exchange(m_looping, {})) {
            if (device != nullptr && device->features().timing) {
                device->stop_at(voice, device->time() + static_cast<double>(k_sound_fade),
                                k_sound_fade);
            } else {
                m_uses.audio->stop(voice);
            }
        }
    }
    m_voices.clear();
    m_values.clear();
    m_missing.clear();
    m_playing = nullptr;
}

} // namespace dream::runtime
