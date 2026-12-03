// Characters (docs/guides/animation.md): two walkers lap an oval, carried on by their clips' root
// motion (ADR 0068). The game only picks their clips: "walk" for three seconds along a straight
// side, then "walk_turn" for four, half a turn, around an end, fading from one to the other. A third
// walker stands in the middle playing "idle". Nothing moves them but their animation.
//
// The game also watches the walkers' feet: while one bears weight it should stay where it was put
// down, and the report at the end says whether it did ("feet=planted").
//
// The walker's events file marks each footstep (ADR 0069). On each, the game kicks up a puff of
// dust where the foot landed and plays a step there, and checks that the foot was on the ground
// ("footing=sure").
//
// Controls: turn and zoom with A/D and W/S, the arrows, a gamepad's left stick and triggers, or by
// dragging with a finger or the mouse. Space, or a gamepad's south button, pauses. Escape quits.

#include "dream/core/log.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/game.h"
#include "dream/runtime/particles.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "sample_camera.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace dream;

namespace {

constexpr double k_step = 1.0 / 60.0;
// Three steps' cycles of "walk" cover a straight side; four of "walk_turn" turn half a turn.
constexpr double k_straight_seconds = 3.0;
constexpr double k_turn_seconds = 4.0;
constexpr float k_fade_seconds = 0.2f;
// A foot bearing weight may drift this far in a sixtieth of a second, a tenth of how far the
// walker goes in that time, from the clip's keys being a thirtieth of a second apart.
constexpr float k_most_slide = 0.004f;
// A foot landing on a footstep is this close to the ground, as far above it as at rest.
constexpr float k_most_lift = 0.02f;
constexpr std::uint32_t k_dust_particles = 16;
// Puffs start this far above the ground, so it doesn't hide their lower half.
constexpr float k_dust_height = 0.08f;

// One walker going round the oval.
struct Strider {
    runtime::Entity entity = runtime::k_no_entity;
    // Its own dust emitter: one emitter's bursts in one frame all come from one place with the
    // gpu module, and both walkers step in the same frames.
    runtime::Entity dust = runtime::k_no_entity;
    double until_change = k_straight_seconds;
    bool turning = false;
    // Where each foot was in the world last time, and which one was lower.
    std::array<core::Vec3, 2> feet{};
    int lower = -1;
};

class CharactersSample final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // Before the scene loads, so its "animator" and "particle_emitter" components are known.
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_particles.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_audio.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto step = app.assets().load<runtime::SoundAsset>("assets:/sounds/step.wav");
            step.has_value()) {
            m_step_sound = std::move(step).value();
        } else {
            DREAM_LOG_WARNING("{}", step.error().message);
        }
        auto world = app.scenes().load("assets:/scenes/characters.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_camera.attach(*m_world);
        for (const char* name : {"first", "second"}) {
            const runtime::Entity entity = m_world->find(name);
            if (entity == runtime::k_no_entity) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("The scene needs a walker named '{}'", name)};
            }
            m_striders.push_back(Strider{.entity = entity});
        }
        // The scene's dust for the first walker, and a copy of it for each of the others.
        const runtime::Entity dust = m_world->find("dust");
        const auto* const puff = dust == runtime::k_no_entity
                                     ? nullptr
                                     : m_world->registry().try_get<runtime::ParticleEmitter>(dust);
        if (puff == nullptr) {
            return core::Error{core::ErrorCode::InvalidArgument, "The scene needs dust"};
        }
        for (std::size_t index = 0; index < m_striders.size(); ++index) {
            if (index == 0) {
                m_striders[index].dust = dust;
                continue;
            }
            runtime::ParticleEmitter copy{.desc = puff->desc, .texture = puff->texture,
                                          .blend = puff->blend};
            copy.desc.seed += static_cast<std::uint32_t>(index);
            m_striders[index].dust = m_world->create_entity();
            m_world->registry().emplace<runtime::ParticleEmitter>(m_striders[index].dust,
                                                                  std::move(copy));
        }
        if (auto found = find_feet(); !found.has_value()) {
            return found;
        }
        m_world->update_transforms();

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        // Checks compare a picture: they walk in fixed steps up to a moment, and hold it there.
        if (const std::optional<double> held = config.get_float("demo.time")) {
            m_quiet = true;
            for (double played = 0.0; played < *held; played += k_step) {
                advance(k_step);
            }
            m_quiet = false;
            m_held = true;
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        m_camera.update(app, static_cast<float>(time.delta_seconds));
        if (app.input().was_pressed("pause")) {
            m_paused = !m_paused;
        }
        advance(m_held || m_paused ? 0.0 : time.delta_seconds);
        m_audio.update(m_world.get());
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size());
    }

    void on_stop(runtime::App& /*app*/) override {
        const auto walkers = m_world->registry().view<const runtime::Animator>().size();
        const char* feet = m_measured == 0                 ? "unmeasured"
                           : m_most_slide <= k_most_slide ? "planted"
                                                           : "sliding";
        const char* footing = m_steps == 0                ? "unmeasured"
                              : m_most_lift <= k_most_lift ? "sure"
                                                           : "lifted";
        const std::string report = std::format(
            "frames={} draws={} walkers={} feet={} slide={:.2f}mm steps={} footing={} "
            "lift={:.1f}mm",
            m_frames, m_renderer.last_draw_count(), walkers, feet, m_most_slide * 1000.0f, m_steps,
            footing, m_most_lift * 1000.0f);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // The walker's feet: their joints' places in its skin, and where each is at rest.
    core::Result<void> find_feet() {
        const runtime::MeshRenderer& mesh =
            m_world->registry().get<runtime::MeshRenderer>(m_striders.front().entity);
        const runtime::ModelAsset& model = *mesh.model;
        for (std::size_t foot = 0; foot < 2; ++foot) {
            const std::string_view name = foot == 0 ? "foot_l" : "foot_r";
            const auto joint = std::ranges::find(model.skeleton.names, name);
            if (joint == model.skeleton.names.end() || model.skins.empty()) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("The walker has no joint '{}'", name)};
            }
            const auto index = static_cast<std::uint32_t>(joint - model.skeleton.names.begin());
            const std::vector<std::uint32_t>& joints = model.skins.front().joints;
            const auto in_skin = std::ranges::find(joints, index);
            if (in_skin == joints.end()) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("The walker's skin has no '{}'", name)};
            }
            m_foot_in_skin[foot] = static_cast<std::size_t>(in_skin - joints.begin());
            const std::optional<core::Mat4> bind =
                core::inverse(model.skins.front().inverse_bind[m_foot_in_skin[foot]]);
            m_foot_at_rest[foot] = bind.has_value() ? core::transform_point(*bind, core::Vec3{})
                                                    : core::Vec3{};
        }
        return {};
    }

    void advance(double seconds) {
        for (Strider& strider : m_striders) {
            strider.until_change -= seconds;
            if (strider.until_change <= 1e-6) {
                strider.turning = !strider.turning;
                strider.until_change += strider.turning ? k_turn_seconds : k_straight_seconds;
                if (auto played = m_animation.play(*m_world, strider.entity,
                                                   strider.turning ? "walk_turn" : "walk",
                                                   k_fade_seconds);
                    !played.has_value()) {
                    DREAM_LOG_WARNING("{}", played.error().message);
                }
            }
        }
        // Animation first: root motion moves the walkers' transforms, which the world then places.
        m_animation.update(*m_world, seconds);
        m_world->update_transforms();
        if (seconds > 0.0) {
            watch_feet();
        }
        for (const runtime::AnimationEvent& event : m_animation.events()) {
            if (event.name == "footstep_left") {
                step(event.entity, 0);
            } else if (event.name == "footstep_right") {
                step(event.entity, 1);
            }
        }
        m_particles.update(*m_world, seconds);
    }

    // Where a walker's foot is in the world, as it was last posed.
    core::Vec3 foot_in_world(runtime::Entity walker, std::size_t foot) const {
        const runtime::Registry& registry = m_world->registry();
        const auto& animator = registry.get<runtime::Animator>(walker);
        const core::Mat4& placed = registry.get<runtime::WorldTransform>(walker).matrix;
        if (animator.skinning.empty()) {
            return core::transform_point(placed, m_foot_at_rest[foot]);
        }
        return core::transform_point(placed * animator.skinning.front()[m_foot_in_skin[foot]],
                                     m_foot_at_rest[foot]);
    }

    // A foot came down: dust and a step where it landed, which should be on the ground.
    void step(runtime::Entity walker, std::size_t foot) {
        const auto strider = std::ranges::find(m_striders, walker, &Strider::entity);
        if (strider == m_striders.end()) {
            return;
        }
        const core::Vec3 landed = foot_in_world(walker, foot);
        const float ground = m_world->registry().get<runtime::WorldTransform>(walker).matrix
                                 .columns[3].y;
        m_most_lift = std::max(m_most_lift, landed.y - ground - m_foot_at_rest[foot].y);
        ++m_steps;

        // The walker's dust emitter gives off each puff where it is told, and the puffs stay there.
        runtime::Registry& registry = m_world->registry();
        const core::Vec3 at{landed.x, ground + k_dust_height, landed.z};
        registry.get<runtime::Transform>(strider->dust).position = at;
        registry.get<runtime::WorldTransform>(strider->dust).matrix = core::translation(at);
        m_particles.burst(*m_world, strider->dust, k_dust_particles);
        if (!m_quiet && m_step_sound.get() != nullptr) {
            m_audio.play_at(m_step_sound, landed, audio::PlayDesc{.volume = 0.5f});
        }
    }

    // While a walker walks straight on, the foot bearing its weight, the lower one, should stay put.
    void watch_feet() {
        const runtime::Registry& registry = m_world->registry();
        for (Strider& strider : m_striders) {
            const auto& animator = registry.get<runtime::Animator>(strider.entity);
            if (animator.clip != "walk" || animator.fade_left > 0.0f ||
                animator.skinning.empty()) {
                strider.lower = -1;
                continue;
            }
            const core::Mat4& placed = registry.get<runtime::WorldTransform>(strider.entity).matrix;
            std::array<core::Vec3, 2> feet{};
            for (std::size_t foot = 0; foot < 2; ++foot) {
                feet[foot] = core::transform_point(
                    placed * animator.skinning.front()[m_foot_in_skin[foot]], m_foot_at_rest[foot]);
            }
            const int lower = feet[0].y <= feet[1].y ? 0 : 1;
            if (lower == strider.lower) {
                const core::Vec3 was = strider.feet[static_cast<std::size_t>(lower)];
                const core::Vec3 now = feet[static_cast<std::size_t>(lower)];
                m_most_slide = std::max(m_most_slide, std::hypot(now.x - was.x, now.z - was.z));
                ++m_measured;
            }
            strider.feet = feet;
            strider.lower = lower;
        }
    }

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    runtime::Particles m_particles;
    runtime::Audio m_audio;
    runtime::AssetRef<runtime::SoundAsset> m_step_sound;
    std::unique_ptr<runtime::World> m_world;
    samples::SampleCamera m_camera;
    std::vector<Strider> m_striders;
    std::array<std::size_t, 2> m_foot_in_skin{};
    std::array<core::Vec3, 2> m_foot_at_rest{};
    float m_most_slide = 0.0f;
    std::int64_t m_measured = 0;
    float m_most_lift = 0.0f;
    std::int64_t m_steps = 0;
    // While a check plays up to its moment: no sounds.
    bool m_quiet = false;
    bool m_held = false;
    bool m_paused = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<CharactersSample>();
}
