#pragma once

#include "dream/camera_rig/camera_rig.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/physics3d/physics3d.h"
#include "dream/runtime/ecs.h"

#include <cstdint>
#include <memory>

namespace dream::runtime {

class App;
class Physics3D;
class World;

// The world's camera, behind the character that the player controls (ADR 0160). How it moves is the
// project's camera_rig module. Typical use:
//
//     on_start:   camera.initialize(app); physics.initialize(app); load the scene;
//                 camera.attach(world.get(), &physics); camera.follow(hero);
//                 app.set_mouse_captured(true);
//     on_update:  physics.update_transforms(app.fixed_step_alpha());
//                 camera.update(app, seconds);
//                 character.walk = camera.walk(app) * k_speed;
//                 world->update_transforms();
//
// It turns with the mouse while App::set_mouse_captured holds it, and with these actions, if the
// project has them:
//
//     [input.actions]
//     look_left = ["gamepad:right_stick_left"]
//     look_right = ["gamepad:right_stick_right"]
//     look_up = ["gamepad:right_stick_up"]
//     look_down = ["gamepad:right_stick_down"]
//
// and walk() reads move_left, move_right, move_forward and move_back. How fast it turns:
//
//     [camera]
//     mouse_sensitivity = 0.08   # Degrees for each of the mouse's counts.
//     stick_speed = 180.0        # Degrees a second, pushed all the way.
//     invert_y = false
class FollowCamera {
public:
    // For the game's settings menu to change.
    struct Look {
        float mouse_sensitivity = 0.08f;
        float stick_speed = 180.0f;
        bool invert_y = false;
    };

    // Creates the configured camera_rig module. Fails if the project lists none.
    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<camera_rig::CameraRig> rig);

    // Moves `world`'s active camera from now on, which mustn't have a parent, keeping it out of the
    // walls of `physics`, if given. With nullptr, nothing. Follows nothing until told to.
    void attach(World* world, const Physics3D* physics);

    // What it follows: its Transform's position is the character's feet. The camera goes there at
    // once, and looks the way the scene's camera did when it was attached.
    void follow(Entity subject);
    [[nodiscard]] Entity subject() const noexcept {
        return m_subject;
    }

    void set_aiming(bool aiming) noexcept {
        m_aiming = aiming;
    }
    [[nodiscard]] bool aiming() const noexcept {
        return m_aiming;
    }

    // Keeps an entity in view, `height` above its position, until given k_no_entity or it is
    // destroyed.
    void lock_on(Entity target, float height = 1.0f) noexcept {
        m_target = target;
        m_target_height = height;
    }
    // k_no_entity without one.
    [[nodiscard]] Entity locked_on() const;

    // The layers whose bodies the camera stays out of. All by default. A game leaves out what is
    // small or moves, such as debris and enemies, which would push the camera about.
    void set_obstacle_layers(std::uint32_t layers) noexcept {
        m_obstacle_layers = layers;
    }

    // Reads the player's turning and moves the camera. Call once a frame, after
    // Physics3D::update_transforms and before World::update_transforms.
    void update(const App& app, float seconds);

    // Where the player pushes over the ground, seen from the camera: at most 1 long, less for a
    // stick pushed a little.
    [[nodiscard]] core::Vec3 walk(const App& app) const;

    [[nodiscard]] Look& look() noexcept {
        return m_look;
    }

    // For its view and direction. Null until initialized.
    [[nodiscard]] camera_rig::CameraRig* rig() const noexcept {
        return m_rig.get();
    }

private:
    std::unique_ptr<camera_rig::CameraRig> m_rig;
    World* m_world = nullptr;
    const Physics3D* m_physics = nullptr;
    Entity m_subject = k_no_entity;
    Entity m_target = k_no_entity;
    float m_target_height = 1.0f;
    std::uint32_t m_obstacle_layers = physics3d::k_all_layers;
    Look m_look;
    bool m_aiming = false;
};

} // namespace dream::runtime
