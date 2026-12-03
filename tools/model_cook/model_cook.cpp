// Cooks a model at build time: makes its levels of detail (ADR 0042) and builds its clips (ADR
// 0072). It reads a .glb as the runtime does, gives it tangents if the game's platform lists a
// tangent generator, makes its simpler versions with the mesh simplifier that platform lists, and
// writes them to a .lods file; and it builds each clip with the animation module the platform
// lists, leaving out keys that change little, into a .clips file. The runtime reads both in place
// of making them as the model loads.
//
//     dream_model_cook <model.glb> <model.lods> <dream.toml> <windows|android|linux> [<model.clips>]
//
// The game's dream.toml gives the [lods] and [clips] settings and the platform's module lists.
// Whatever there is nothing to cook for, as with `[lods] cook = false`, `levels = 0`, no mesh
// simplifier listed, `[clips] cook = false`, no animation module that cooks, or a model without
// clips, gets an empty file, which the runtime ignores.

#include "dream/animation/animation.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/mesh_simplifier/mesh_simplifier.h"
#include "dream/runtime/model.h"
#include "dream/tangent_generator/tangent_generator.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_animation_ozz(core::ModuleRegistry& registry);
[[nodiscard]] core::Result<void> register_animation_null(core::ModuleRegistry& registry);
[[nodiscard]] core::Result<void> register_mesh_simplifier_meshoptimizer(
    core::ModuleRegistry& registry);
[[nodiscard]] core::Result<void> register_tangent_generator_mikktspace(
    core::ModuleRegistry& registry);
[[nodiscard]] core::Result<void> register_mesh_simplifier_null(core::ModuleRegistry& registry);
[[nodiscard]] core::Result<void> register_tangent_generator_null(core::ModuleRegistry& registry);
} // namespace dream::modules

using namespace dream;

namespace {

std::optional<std::vector<std::byte>> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::vector<char> chars((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::byte> bytes(chars.size());
    for (std::size_t index = 0; index < chars.size(); ++index) {
        bytes[index] = static_cast<std::byte>(chars[index]);
    }
    return bytes;
}

bool write_file(const std::filesystem::path& path, std::span<const std::byte> bytes) {
    std::error_code ignored;
    std::filesystem::create_directories(path.parent_path(), ignored);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

int fail(std::string_view model, std::string_view message) {
    std::fprintf(stderr, "dream_model_cook: %.*s: %.*s\n", static_cast<int>(model.size()),
                 model.data(), static_cast<int>(message.size()), message.data());
    return 1;
}

} // namespace

// The platform's list of modules for `interface`, or none.
std::vector<std::string> listed(const core::Config& config, std::string_view platform,
                                std::string_view interface) {
    const auto names =
        config.get_string_list(std::format("modules.{}.{}", platform, interface));
    return names.has_value() ? std::vector<std::string>(names->begin(), names->end())
                             : std::vector<std::string>{};
}

// The model's clips built by the platform's animation module, as `ModelClip::cooked`, in a .clips
// file; empty if there is nothing to cook. A clip the module can't build is left uncooked, for the
// runtime to report as it builds it.
core::Result<std::vector<std::byte>> cook_clips(runtime::ModelData& data,
                                                std::span<const std::byte> source,
                                                const core::Config& config,
                                                std::string_view platform,
                                                core::ModuleRegistry& registry,
                                                std::string_view model_name) {
    const core::Result<runtime::ClipOptions> options = runtime::read_clip_options(config);
    if (!options.has_value()) {
        return options.error();
    }
    const std::vector<std::string> modules = listed(config, platform, "animation");
    if (!options.value().cook || modules.empty() || data.clips.empty()) {
        return std::vector<std::byte>{};
    }
    auto created = registry.create<animation::AnimationSystem>(modules, config);
    if (!created.has_value()) {
        return created.error();
    }
    animation::AnimationSystem& system = *created.value().instance;
    if (system.cooked_format().empty()) {
        return std::vector<std::byte>{};
    }
    const runtime::ModelSkeleton& skeleton = data.skeleton;
    const core::Result<animation::SkeletonHandle> made = system.create_skeleton(
        animation::SkeletonDesc{.parents = skeleton.parents,
                                .rest_pose = skeleton.rest_pose,
                                .names = skeleton.names});
    if (!made.has_value()) {
        return made.error();
    }
    for (runtime::ModelClip& clip : data.clips) {
        core::Result<std::vector<std::byte>> cooked = system.cook_clip(
            made.value(),
            animation::ClipDesc{.name = clip.name, .duration = clip.duration, .tracks = clip.tracks},
            animation::CookOptions{.tolerance = options.value().tolerance});
        if (cooked.has_value()) {
            clip.cooked = std::move(cooked).value();
        } else {
            std::fprintf(stderr, "dream_model_cook: %.*s: clip '%s' isn't cooked: %s\n",
                         static_cast<int>(model_name.size()), model_name.data(),
                         clip.name.c_str(), cooked.error().message.c_str());
        }
    }
    return runtime::write_cooked_clips(data, source, system.cooked_format());
}

int main(int argc, char** argv) {
    if (argc != 5 && argc != 6) {
        std::fprintf(stderr, "Usage: dream_model_cook <model.glb> <model.lods> <dream.toml> "
                             "<windows|android|linux> [<model.clips>]\n");
        return 2;
    }
    const std::filesystem::path model_path = argv[1];
    const std::filesystem::path output_path = argv[2];
    const std::optional<std::filesystem::path> clips_path =
        argc == 6 ? std::optional<std::filesystem::path>(argv[5]) : std::nullopt;
    const std::string model_name = model_path.filename().string();
    const std::string platform = argv[4];

    const std::optional<std::vector<std::byte>> config_file = read_file(argv[3]);
    if (!config_file.has_value()) {
        return fail(model_name, "the game's configuration can't be read");
    }
    const std::string config_text(reinterpret_cast<const char*>(config_file->data()),
                                  config_file->size());
    const core::Result<core::Config> config = core::Config::parse(config_text);
    if (!config.has_value()) {
        return fail(model_name, config.error().message);
    }
    const core::Result<runtime::LodOptions> options = runtime::read_lod_options(config.value());
    if (!options.has_value()) {
        return fail(model_name, options.error().message);
    }
    // A platform that lists no mesh simplifier makes no simpler versions as models load, so it
    // gets none from the build either.
    const std::vector<std::string> simplifiers = listed(config.value(), platform, "mesh_simplifier");
    const bool lods = options.value().cook && options.value().levels > 0 && !simplifiers.empty();

    const std::optional<std::vector<std::byte>> file = read_file(model_path);
    if (!file.has_value()) {
        return fail(model_name, "can't be read");
    }
    // Images beside the model, as the runtime reads them. They don't change the geometry, but the
    // model is read the same way, so it fails or succeeds as it would in the game.
    const std::filesystem::path folder = model_path.parent_path();
    const runtime::ModelFileReader read_image =
        [&folder](std::string_view relative) -> core::Result<std::vector<std::byte>> {
        std::optional<std::vector<std::byte>> image = read_file(folder / std::string(relative));
        if (!image.has_value()) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("'{}' does not exist", relative)};
        }
        return std::move(image).value();
    };
    core::Result<runtime::ModelData> data = runtime::parse_glb(file.value(), read_image);
    if (!data.has_value()) {
        return fail(model_name, data.error().message);
    }

    core::ModuleRegistry registry;
    if (!modules::register_animation_ozz(registry).has_value() ||
        !modules::register_animation_null(registry).has_value() ||
        !modules::register_mesh_simplifier_meshoptimizer(registry).has_value() ||
        !modules::register_mesh_simplifier_null(registry).has_value() ||
        !modules::register_tangent_generator_mikktspace(registry).has_value() ||
        !modules::register_tangent_generator_null(registry).has_value()) {
        return fail(model_name, "the modules can't be registered");
    }

    // Clips first: they don't depend on the geometry.
    if (clips_path.has_value()) {
        const core::Result<std::vector<std::byte>> clips =
            cook_clips(data.value(), file.value(), config.value(), platform, registry, model_name);
        if (!clips.has_value()) {
            return fail(model_name, clips.error().message);
        }
        if (!write_file(*clips_path, clips.value())) {
            return fail(model_name, "can't write the clips");
        }
    }
    if (!lods) {
        return write_file(output_path, {}) ? 0 : fail(model_name, "can't write the output");
    }

    // Tangents first, exactly as the game would make them on this platform, since they can add
    // vertices that the simpler versions then use.
    if (const std::vector<std::string> tangents_listed =
            listed(config.value(), platform, "tangent_generator");
        !tangents_listed.empty()) {
        auto tangents =
            registry.create<tangent_generator::TangentGenerator>(tangents_listed, config.value());
        if (!tangents.has_value()) {
            return fail(model_name, tangents.error().message);
        }
        if (const core::Result<void> made =
                runtime::generate_tangents(data.value(), *tangents.value().instance);
            !made.has_value()) {
            return fail(model_name, made.error().message);
        }
    }

    // The platform's first choice, as the game would pick it.
    auto simplifier =
        registry.create<mesh_simplifier::MeshSimplifier>(simplifiers, config.value());
    if (!simplifier.has_value()) {
        return fail(model_name, simplifier.error().message);
    }
    if (const core::Result<void> made = runtime::generate_lods(
            data.value(), *simplifier.value().instance, options.value());
        !made.has_value()) {
        return fail(model_name, made.error().message);
    }

    const std::vector<std::byte> cooked =
        runtime::write_cooked_lods(data.value(), file.value(), options.value());
    if (!write_file(output_path, cooked)) {
        return fail(model_name, "can't write the output");
    }
    return 0;
}
