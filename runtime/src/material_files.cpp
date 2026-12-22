// Reading the files that give a model's materials the game's shaders (ADR 0143). Apart from
// model_parse.cpp, which the model cook tool builds too, as cooking needs none of this.

#include "dream/core/config.h"
#include "dream/runtime/model.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <functional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

std::string materials_path(std::string_view model_path) {
    const std::size_t dot = model_path.rfind('.');
    const std::size_t slash = model_path.rfind('/');
    const bool ending =
        dot != std::string_view::npos && (slash == std::string_view::npos || dot > slash);
    return std::string(ending ? model_path.substr(0, dot) : model_path) + ".materials.toml";
}

std::string folder_materials_path(std::string_view model_path) {
    // Nothing found is npos, which is one less than 0: a name without a folder.
    return std::string(model_path.substr(0, model_path.rfind('/') + 1)) + "materials.toml";
}

namespace {

// Blender calls a material's copies "leaves.001", "leaves.002" and so on: "leaves" for those.
std::string_view without_copy_number(std::string_view name) {
    const std::size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || name.size() - dot != 4 ||
        name.find_first_not_of("0123456789", dot + 1) != std::string_view::npos) {
        return name;
    }
    return name.substr(0, dot);
}

// One table of a material file onto a material.
core::Result<void> read_material_table(const core::Config& config, std::string_view table,
                                       ModelMaterialData& material) {
    const auto invalid = [&](std::string message) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("material '{}': {}", table, message)};
    };
    for (const std::string_view key : config.keys_in(table)) {
        const std::string path = std::format("{}.{}", table, key);
        if (key == "shader") {
            const auto shader = config.get_string(path);
            if (!shader.has_value() || shader->empty()) {
                return invalid("shader isn't a name");
            }
            material.shader = *shader;
        } else if (key == "moves") {
            const auto moves = config.get_float(path);
            if (!moves.has_value() || !(*moves >= 0.0)) {
                return invalid("moves isn't a distance, 0 or more");
            }
            material.shader_moves = static_cast<float>(*moves);
        } else if (key == "alpha_mode") {
            const std::string_view mode = config.get_string(path).value_or("");
            if (mode == "opaque") {
                material.alpha_mode = renderer::AlphaMode::Opaque;
            } else if (mode == "mask") {
                material.alpha_mode = renderer::AlphaMode::Mask;
            } else if (mode == "blend") {
                material.alpha_mode = renderer::AlphaMode::Blend;
            } else {
                return invalid("alpha_mode must be \"opaque\", \"mask\" or \"blend\"");
            }
        } else if (key == "double_sided") {
            const auto double_sided = config.get_bool(path);
            if (!double_sided.has_value()) {
                return invalid("double_sided isn't true or false");
            }
            material.double_sided = *double_sided;
        } else if (const auto number = config.get_float(path); number.has_value()) {
            material.shader_parameters.set(key, static_cast<float>(*number));
        } else {
            const auto list = config.get_float_list(path);
            if (!list.has_value() || list->empty() || list->size() > 4) {
                return invalid(std::format("'{}' isn't a number or a list of up to four", key));
            }
            std::array<float, 4> values{};
            std::ranges::transform(*list, values.begin(),
                                   [](double value) { return static_cast<float>(value); });
            material.shader_parameters.set(key, std::span(values).first(list->size()));
        }
    }
    if (material.shader.empty()) {
        return invalid("it has no shader");
    }
    return {};
}

} // namespace

core::Result<std::vector<std::string>>
read_material_files(ModelData& model, std::string_view model_file, std::string_view folder_file) {
    std::array<core::Config, 2> files;
    for (std::size_t file = 0; file < files.size(); ++file) {
        core::Result<core::Config> parsed =
            core::Config::parse(file == 0 ? model_file : folder_file);
        if (!parsed.has_value()) {
            return core::Error{parsed.error().code, std::format("{} material file: {}",
                                                                file == 0 ? "its" : "the folder's",
                                                                parsed.error().message)};
        }
        files[file] = std::move(parsed).value();
    }

    std::vector<ModelMaterialData> materials = model.materials;
    std::set<std::string, std::less<>> used;
    for (ModelMaterialData& material : materials) {
        const std::array<std::string_view, 2> names{material.name,
                                                    without_copy_number(material.name)};
        const auto apply = [&]() -> core::Result<void> {
            for (const core::Config& config : files) {
                for (const std::string_view name : names) {
                    if (name.empty() || config.keys_in(name).empty()) {
                        continue;
                    }
                    if (&config == files.data()) {
                        used.emplace(name);
                    }
                    return read_material_table(config, name, material);
                }
            }
            return {};
        };
        if (const core::Result<void> applied = apply(); !applied.has_value()) {
            return applied.error();
        }
    }
    model.materials = std::move(materials);

    // A name with a dot in it, as copies have, is a table in a table.
    std::vector<std::string> unknown;
    const auto check = [&](const auto& self, const std::string& table) -> void {
        if (!files[0].keys_in(table).empty() && !used.contains(table)) {
            unknown.push_back(table);
        }
        for (const std::string_view inner : files[0].tables_in(table)) {
            self(self, std::format("{}.{}", table, inner));
        }
    };
    for (const std::string_view table : files[0].tables_in("")) {
        check(check, std::string(table));
    }
    return unknown;
}

} // namespace dream::runtime
