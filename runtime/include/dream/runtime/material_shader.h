#pragma once

#include "dream/core/math/vector.h"
#include "dream/renderer/material_shader.h"
#include "dream/runtime/asset_manager.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

// Values for a game's material shader's parameters, by name (ADR 0143): those a material file gives
// a material, and those an entity has of its own, in MeshRenderer::parameters.
//
//     mesh.parameters.set("strength", 0.4f);
//     mesh.parameters.set("tip_color", core::Vec3{1.0f, 0.5f, 0.2f});
class MaterialParameters {
public:
    struct Value {
        std::string name;
        // As many as `count`, and 0 past those.
        core::Vec4 value{0.0f, 0.0f, 0.0f, 0.0f};
        std::uint32_t count = 1;

        bool operator==(const Value&) const = default;
    };

    void set(std::string_view name, float value);
    void set(std::string_view name, core::Vec2 value);
    void set(std::string_view name, core::Vec3 value);
    void set(std::string_view name, core::Vec4 value);
    // One to four numbers. Any other count does nothing.
    void set(std::string_view name, std::span<const float> values);
    // Goes back to the material's own value.
    void remove(std::string_view name);
    void clear() noexcept {
        m_values.clear();
    }

    [[nodiscard]] const Value* find(std::string_view name) const;
    [[nodiscard]] std::span<const Value> values() const noexcept {
        return m_values;
    }
    [[nodiscard]] bool empty() const noexcept {
        return m_values.empty();
    }

    bool operator==(const MaterialParameters&) const = default;

private:
    // A handful at most, so looked through in order.
    std::vector<Value> m_values;
};

// One of the game's material shaders, as the renderer module loaded it. Reloaded when the build
// compiles it again while the game runs. Its id is 0, for the standard surface, when it couldn't be
// loaded.
struct MaterialShader {
    renderer::MaterialShaderInfo info;
};

// The asset path of a material shader, such as "assets:/shaders/materials/leaves" for "leaves".
[[nodiscard]] std::string material_shader_path(std::string_view name);

// Writes the shader's defaults, then `values` over them, into `out`, which is info.size bytes.
// Values the shader has no parameter for, or of another count, are left out.
void write_material_defaults(const renderer::MaterialShaderInfo& info, std::span<std::byte> out);
void write_material_parameters(const renderer::MaterialShaderInfo& info,
                               const MaterialParameters& values, std::span<std::byte> out);

// What is wrong with `values` for this shader, one line each, such as a name it doesn't have.
[[nodiscard]] std::vector<std::string>
check_material_parameters(const renderer::MaterialShaderInfo& info,
                          const MaterialParameters& values);

} // namespace dream::runtime
