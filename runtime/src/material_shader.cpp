#include "dream/runtime/material_shader.h"

#include "dream/core/assert.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>

namespace dream::runtime {
namespace {

void write(const renderer::MaterialShaderParameter& parameter, const core::Vec4& value,
           std::span<std::byte> out) {
    const std::array<float, 4> numbers{value.x, value.y, value.z, value.w};
    std::memcpy(out.data() + parameter.offset, numbers.data(),
                parameter.components * sizeof(float));
}

const renderer::MaterialShaderParameter* find_parameter(const renderer::MaterialShaderInfo& info,
                                                        std::string_view name) {
    const auto found =
        std::ranges::find(info.parameters, name, &renderer::MaterialShaderParameter::name);
    return found == info.parameters.end() ? nullptr : &*found;
}

} // namespace

void MaterialParameters::set(std::string_view name, float value) {
    set(name, std::span(&value, 1));
}

void MaterialParameters::set(std::string_view name, core::Vec2 value) {
    set(name, std::array{value.x, value.y});
}

void MaterialParameters::set(std::string_view name, core::Vec3 value) {
    set(name, std::array{value.x, value.y, value.z});
}

void MaterialParameters::set(std::string_view name, core::Vec4 value) {
    set(name, std::array{value.x, value.y, value.z, value.w});
}

void MaterialParameters::set(std::string_view name, std::span<const float> values) {
    if (values.empty() || values.size() > 4) {
        return;
    }
    std::array<float, 4> numbers{};
    std::ranges::copy(values, numbers.begin());
    auto found = std::ranges::find(m_values, name, &Value::name);
    if (found == m_values.end()) {
        found = m_values.insert(m_values.end(), Value{.name = std::string(name)});
    }
    found->value = core::Vec4{numbers[0], numbers[1], numbers[2], numbers[3]};
    found->count = static_cast<std::uint32_t>(values.size());
}

void MaterialParameters::remove(std::string_view name) {
    std::erase_if(m_values, [&](const Value& value) { return value.name == name; });
}

const MaterialParameters::Value* MaterialParameters::find(std::string_view name) const {
    const auto found = std::ranges::find(m_values, name, &Value::name);
    return found == m_values.end() ? nullptr : &*found;
}

std::string material_shader_path(std::string_view name) {
    return std::format("assets:/shaders/materials/{}", name);
}

void write_material_defaults(const renderer::MaterialShaderInfo& info, std::span<std::byte> out) {
    DREAM_ASSERT(out.size() >= info.size, "No room for the shader's parameters");
    std::ranges::fill(out, std::byte{0});
    for (const renderer::MaterialShaderParameter& parameter : info.parameters) {
        write(parameter, parameter.fallback, out);
    }
}

void write_material_parameters(const renderer::MaterialShaderInfo& info,
                               const MaterialParameters& values, std::span<std::byte> out) {
    DREAM_ASSERT(out.size() >= info.size, "No room for the shader's parameters");
    for (const MaterialParameters::Value& value : values.values()) {
        const renderer::MaterialShaderParameter* const parameter = find_parameter(info, value.name);
        if (parameter != nullptr && parameter->components == value.count) {
            write(*parameter, value.value, out);
        }
    }
}

std::vector<std::string> check_material_parameters(const renderer::MaterialShaderInfo& info,
                                                   const MaterialParameters& values) {
    std::vector<std::string> problems;
    for (const MaterialParameters::Value& value : values.values()) {
        const renderer::MaterialShaderParameter* const parameter = find_parameter(info, value.name);
        if (parameter == nullptr) {
            problems.push_back(std::format("it has no parameter '{}'", value.name));
        } else if (parameter->components != value.count) {
            problems.push_back(std::format("its parameter '{}' takes {} numbers, not {}",
                                           value.name, parameter->components, value.count));
        }
    }
    return problems;
}

} // namespace dream::runtime
