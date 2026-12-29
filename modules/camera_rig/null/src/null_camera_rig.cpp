// Leaves the camera where the scene has it, for fixed cameras and projects without a character.

#include "dream/camera_rig/camera_rig.h"
#include "dream/core/module_registry.h"

#include <memory>
#include <optional>

namespace dream::modules {
namespace {

using namespace camera_rig;

class NullCameraRig final : public CameraRig {
public:
    void set_view(View view, bool /*at_once*/) override {
        m_view = view;
    }
    View view() const override {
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

    void reset() override {}

    std::optional<CameraPose> update(const RigInput& /*input*/,
                                     const Obstacles& /*obstacles*/) override {
        return std::nullopt;
    }

private:
    View m_view = View::OverShoulder;
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
};

core::Result<std::unique_ptr<CameraRig>> create(const core::Config& /*config*/) {
    return std::unique_ptr<CameraRig>{std::make_unique<NullCameraRig>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_camera_rig_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<CameraRig>{.name = "null", .create = &create});
}

} // namespace dream::modules
