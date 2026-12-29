#include "dream/runtime/follow_camera.h"

#include "dream/runtime/app.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "fake_physics.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Quat;
using core::Vec3;
using doctest::Approx;

namespace {

struct RigState {
    camera_rig::RigInput input;
    float clear = 0.0f;
    int resets = 0;
    bool moves = true;
};

// Puts the camera 3 m behind, and remembers what it was given.
class FakeRig final : public camera_rig::CameraRig {
public:
    explicit FakeRig(RigState& state) : m_state(state) {}

    void set_view(camera_rig::View view, bool) override {
        m_view = view;
    }
    camera_rig::View view() const override {
        return m_view;
    }
    void set_direction(float yaw, float pitch) override {
        m_yaw = yaw;
        m_pitch = pitch;
    }
    float yaw() const override {
        return m_yaw;
    }
    float pitch() const override {
        return m_pitch;
    }
    void reset() override {
        ++m_state.resets;
    }
    std::optional<camera_rig::CameraPose> update(const camera_rig::RigInput& input,
                                                 const camera_rig::Obstacles& obstacles) override {
        m_state.input = input;
        m_state.clear = obstacles.clear_distance(input.subject, {0.0f, 0.0f, 1.0f}, 3.0f, 0.2f);
        if (!m_state.moves) {
            return std::nullopt;
        }
        return camera_rig::CameraPose{input.subject + Vec3{0.0f, 0.0f, m_state.clear},
                                      camera_rig::look_rotation(m_yaw, m_pitch), 55.0f};
    }

private:
    RigState& m_state;
    camera_rig::View m_view = camera_rig::View::OverShoulder;
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
};

const core::Config k_config = core::Config::parse(R"(
[camera]
mouse_sensitivity = 0.5
stick_speed = 90.0

[input.actions]
look_left = ["key:left"]
look_right = ["key:right"]
move_right = ["key:d"]
move_left = ["key:a"]
move_forward = ["key:w"]
move_back = ["key:s"]
)")
                                  .value();

// The App's input can only be driven by its platform's events, so each test runs a game.
struct CameraGame final : Game {
    RigState rig;
    FakePhysics3DState backend;
    Physics3D physics;
    FollowCamera camera;
    World world;
    Entity lens = k_no_entity;
    Entity hero = k_no_entity;
    std::function<void(App&)> on_frame;

    core::Result<void> on_start(App& app) override {
        REQUIRE(physics.initialize(app, std::make_unique<FakePhysics3D>(backend)).has_value());
        REQUIRE(camera.initialize(app, std::make_unique<FakeRig>(rig)).has_value());
        lens = world.create_entity();
        world.registry().get<Transform>(lens).position = Vec3{0.0f, 0.0f, 0.0f};
        // Looking along -X, a quarter turn to the left.
        world.registry().emplace<Camera>(lens, Camera{.target = Vec3{-5.0f, 0.0f, 0.0f}});
        hero = world.create_entity();
        world.registry().get<Transform>(hero).position = Vec3{1.0f, 0.0f, 0.0f};
        world.registry().emplace<Character3D>(hero);
        world.update_transforms();
        physics.attach(&world);
        physics.step(0.1f);
        camera.attach(&world, &physics);
        camera.follow(hero);
        app.set_mouse_captured(true);
        app.set_mouse_captured(true);
        return {};
    }
    void on_update(App& app, const core::FrameTime&) override {
        camera.update(app, 0.5f);
        on_frame(app);
    }
    void on_stop(App&) override {
        physics.attach(nullptr);
    }
};

void play(CameraGame& game, FakeState& state) {
    App app(std::make_unique<FakePlatform>(state), k_config);
    REQUIRE(app.run(game).has_value());
}

} // namespace

TEST_CASE("FollowCamera starts as the scene's camera looks, and moves it") {
    CameraGame game;
    FakeState state;
    state.script = {k_end_of_frame};
    game.on_frame = [&](App& app) {
        CHECK(game.camera.rig()->yaw() == Approx(core::k_pi / 2.0f));
        const Transform& lens = game.world.registry().get<Transform>(game.lens);
        CHECK(lens.position.x == Approx(1.0f));
        CHECK(lens.position.z == Approx(3.0f));
        CHECK_FALSE(game.world.registry().get<Camera>(game.lens).target.has_value());
        CHECK(game.world.registry().get<Camera>(game.lens).vertical_fov_degrees == Approx(55.0f));
        // The wall search leaves out the hero.
        CHECK(game.backend.filter.ignore == game.backend.characters.begin()->second.state.body);
        CHECK(app.mouse_captured());
        app.request_quit();
    };
    play(game, state);
    // Asked twice, captured once.
    CHECK(state.mouse_captures == std::vector<bool>{true});
}

TEST_CASE("FollowCamera turns with the mouse and a stick, and walks where it looks") {
    CameraGame game;
    FakeState state;
    state.script = {platform::PointerMoved{0.0f, 0.0f, 20.0f, 10.0f},
                    platform::KeyChanged{platform::Key::Right, true},
                    platform::KeyChanged{platform::Key::W, true},
                    platform::KeyChanged{platform::Key::D, true}, k_end_of_frame};
    game.on_frame = [&](App& app) {
        // Half a degree a count, and half a second at 90 degrees a second.
        CHECK(game.rig.input.turn.x == Approx(core::radians(10.0f + 45.0f)));
        CHECK(game.rig.input.turn.y == Approx(core::radians(-5.0f)));
        // Ahead is -X, and to the right of that -Z.
        const Vec3 way = game.camera.walk(app);
        CHECK(core::length(way) == Approx(1.0f));
        CHECK(way.x == Approx(-std::sqrt(0.5f)));
        CHECK(way.z == Approx(-std::sqrt(0.5f)));
        app.request_quit();
    };
    play(game, state);
}

TEST_CASE("FollowCamera stays out of walls, and keeps what it locks on to in view") {
    CameraGame game;
    FakeState state;
    state.script = {k_end_of_frame, k_end_of_frame, k_end_of_frame};
    int frame = 0;
    game.on_frame = [&](App& app) {
        Registry& registry = game.world.registry();
        if (frame == 0) {
            CHECK_FALSE(game.rig.input.lock_on.has_value());
            game.backend.shape_hit = physics3d::RayHit{.distance = 1.25f};
            const Entity enemy = game.world.create_entity();
            registry.get<Transform>(enemy).position = Vec3{4.0f, 0.0f, 4.0f};
            game.camera.lock_on(enemy, 1.5f);
            game.camera.set_aiming(true);
        } else if (frame == 1) {
            CHECK(game.rig.clear == Approx(1.25f));
            CHECK(game.rig.input.aiming);
            REQUIRE(game.rig.input.lock_on.has_value());
            CHECK(game.rig.input.lock_on->y == Approx(1.5f));
            game.world.destroy_entity(game.camera.locked_on());
            // A backend without shapes to cast goes by rays.
            game.backend.features.shape_casts = false;
            game.backend.ray_hit = physics3d::RayHit{.distance = 2.0f};
        } else {
            CHECK_FALSE(game.rig.input.lock_on.has_value());
            CHECK(game.camera.locked_on() == k_no_entity);
            CHECK(game.rig.clear == Approx(1.8f));
            app.request_quit();
        }
        ++frame;
    };
    play(game, state);
    CHECK(frame == 3);
}

TEST_CASE("FollowCamera leaves the scene's camera alone when its module does") {
    CameraGame game;
    game.rig.moves = false;
    FakeState state;
    state.has_mouse = false;
    state.script = {k_end_of_frame};
    game.on_frame = [&](App& app) {
        CHECK(game.world.registry().get<Camera>(game.lens).target.has_value());
        CHECK_FALSE(app.mouse_captured());
        app.request_quit();
    };
    play(game, state);
    CHECK(state.mouse_captures.empty());
}

TEST_CASE("FollowCamera rejects settings that make no sense") {
    for (const char* settings : {"[camera]\nmouse_sensitivity = -1.0",
                                 "[camera]\nstick_speed = \"x\"", "[camera]\ninvert_y = 1"}) {
        CAPTURE(settings);
        FakeState state;
        RigState rig;
        const core::Config config = core::Config::parse(settings).value();
        App app(std::make_unique<FakePlatform>(state), config);
        FollowCamera camera;
        CHECK_FALSE(camera.initialize(app, std::make_unique<FakeRig>(rig)).has_value());
    }
}
