#pragma once

#include "dream/core/config.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::renderer {

// Games' own shaders for their models' materials (ADR 0143, docs/guides/material-shaders.md). The
// build compiles each through the renderer module's shaders, for each graphics API.

// A material shader, by the number the renderer gave it. 0 is the renderer's standard surface.
using MaterialShaderId = std::uint32_t;

// One of a material shader's parameters, where the compiler put it for the device's shader format.
struct MaterialShaderParameter {
    std::string name;
    // From the first parameter's start, in bytes.
    std::uint32_t offset = 0;
    // 1 for a float, up to 4 for a float4.
    std::uint32_t components = 1;
    // Its value until something sets it. The components it hasn't are 0.
    core::Vec4 fallback{0.0f, 0.0f, 0.0f, 0.0f};
};

struct MaterialShaderInfo {
    MaterialShaderId id = 0;
    // The bytes that all the parameters take, which MeshDraw::shader_parameters holds.
    std::uint32_t size = 0;
    std::vector<MaterialShaderParameter> parameters;
};

// More than any material needs, and little enough to send with every draw.
inline constexpr std::uint32_t k_max_material_parameter_bytes = 1024;

// Where the build put a material shader's files, before the device's shader_file_suffix, such as
// "assets:/shaders/materials/leaves/forward.vert" for the renderer's forward.slang.
[[nodiscard]] inline std::string material_shader_file(std::string_view shader,
                                                      std::string_view file) {
    return std::format("assets:/shaders/materials/{}/{}", shader, file);
}

// Reads the file in which the build recorded a shader's parameters, parameters<suffix>.toml. The
// result has no id yet.
[[nodiscard]] inline core::Result<MaterialShaderInfo>
parse_material_parameters(std::string_view text) {
    const core::Result<core::Config> parsed = core::Config::parse(text);
    if (!parsed.has_value()) {
        return parsed.error();
    }
    const core::Config& config = parsed.value();
    const auto bad = [](std::string_view what) {
        return core::Error{core::ErrorCode::ParseError,
                           std::format("A material shader's parameters have a bad {}", what)};
    };
    const auto size = config.get_int("size");
    if (!size.has_value() || *size < 0 || *size > k_max_material_parameter_bytes) {
        return bad(
            std::format("size, which must be from 0 to {} bytes", k_max_material_parameter_bytes));
    }
    MaterialShaderInfo info{.id = 0, .size = static_cast<std::uint32_t>(*size), .parameters = {}};
    for (const std::string_view name : config.tables_in("parameters")) {
        const std::string table = std::format("parameters.{}.", name);
        const auto offset = config.get_int(table + "offset");
        const auto components = config.get_int(table + "components");
        const auto fallback = config.get_float_list(table + "default");
        if (!components.has_value() || *components < 1 || *components > 4 || !offset.has_value() ||
            *offset < 0 || *offset % 4 != 0 || *offset + *components * 4 > *size) {
            return bad(std::format("place for '{}'", name));
        }
        if (!fallback.has_value() || fallback->size() != static_cast<std::size_t>(*components)) {
            return bad(std::format("default for '{}'", name));
        }
        MaterialShaderParameter parameter{.name = std::string(name),
                                          .offset = static_cast<std::uint32_t>(*offset),
                                          .components = static_cast<std::uint32_t>(*components)};
        float* const into[]{&parameter.fallback.x, &parameter.fallback.y, &parameter.fallback.z,
                            &parameter.fallback.w};
        for (std::size_t index = 0; index < fallback->size(); ++index) {
            *into[index] = static_cast<float>((*fallback)[index]);
        }
        info.parameters.push_back(std::move(parameter));
    }
    return info;
}

} // namespace dream::renderer
