// Cooks a model at build time: makes its levels of detail (ADR 0042) and builds its clips (ADR
// 0072). It reads a .glb as the runtime does, gives it tangents if the game's platform lists a
// tangent generator, makes its simpler versions with the mesh simplifier that platform lists, and
// writes them to a .lods file; and it builds each clip with the animation module the platform
// lists, leaving out keys that change little, into a .clips file. The runtime reads both in place
// of making them as the model loads.
//
//     dream_model_cook <model.glb> <model.lods> <dream.toml> <windows|android|linux>
//                      [<model.clips> [<folder>]]
//
// <folder> is where the model's files, such as its textures, are, when not beside it.
//
// It also cooks the images inside a model, as Blender exports them (ADR 0144), in two steps, with
// the texture cooker run between them on each image, by cmake/DreamCookModelImages.cmake:
//
//     dream_model_cook images <model.glb> <folder>
//     dream_model_cook pack <model.glb> <folder> <cooked.glb>
//
// The first writes each image as <folder>/<use>-<hash>.png, its use being color, normal or linear,
// unless <use>-<hash>.ktx2 is there from an earlier build, and lists their names without an ending
// in <folder>/images.txt. The second writes the model with each image replaced by its .ktx2.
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
#include "dream/runtime/model_images.h"
#include "dream/runtime/texture.h"
#include "dream/tangent_generator/tangent_generator.h"
#include "write_png.h"

#include <cstddef>
#include <cstdint>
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
    out.close();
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

// An image of a model to cook, and the name its files go by: its use and a hash of its bytes, so
// one that a new export of the model didn't change keeps its cooked file.
struct ImageToCook {
    runtime::EmbeddedImage image;
    std::string name;
};

// The images in `model` for the texture cooker. Those left out stay as they are.
core::Result<std::vector<ImageToCook>> images_to_cook(std::span<const std::byte> model) {
    core::Result<std::vector<runtime::EmbeddedImage>> images = runtime::embedded_images(model);
    if (!images.has_value()) {
        return images.error();
    }
    std::vector<ImageToCook> found;
    for (runtime::EmbeddedImage& image : images.value()) {
        std::string_view use;
        switch (image.use) {
        case runtime::ModelImageUse::Color:
            use = "color";
            break;
        case runtime::ModelImageUse::Normal:
            use = "normal";
            break;
        case runtime::ModelImageUse::Linear:
            use = "linear";
            break;
        case runtime::ModelImageUse::Mixed:
        case runtime::ModelImageUse::None:
            continue;
        }
        if (runtime::is_ktx2(image.file)) {
            continue;
        }
        // FNV-1a, which is plenty to tell one model's images apart.
        std::uint64_t hash = 14695981039346656037ull;
        for (const std::byte byte : image.file) {
            hash = (hash ^ static_cast<std::uint64_t>(byte)) * 1099511628211ull;
        }
        std::string name = std::format("{}-{:016x}", use, hash);
        found.push_back(ImageToCook{.image = std::move(image), .name = std::move(name)});
    }
    return found;
}

int write_images(const std::filesystem::path& model_path, const std::filesystem::path& folder) {
    const std::string model_name = model_path.filename().string();
    const std::optional<std::vector<std::byte>> model = read_file(model_path);
    if (!model.has_value()) {
        return fail(model_name, "can't be read");
    }
    const core::Result<std::vector<runtime::EmbeddedImage>> all = runtime::embedded_images(*model);
    const core::Result<std::vector<ImageToCook>> images = images_to_cook(*model);
    if (!all.has_value() || !images.has_value()) {
        return fail(model_name, all.has_value() ? images.error().message : all.error().message);
    }
    for (const runtime::EmbeddedImage& image : all.value()) {
        if (image.use == runtime::ModelImageUse::Mixed && !runtime::is_ktx2(image.file)) {
            std::fprintf(stderr,
                         "dream_model_cook: %s: '%s' isn't cooked, as materials read it both as "
                         "colors and as data; give each use an image of its own\n",
                         model_name.c_str(), image.name.c_str());
        }
    }
    std::string list;
    for (const ImageToCook& to_cook : images.value()) {
        const std::string line = to_cook.name + "\n";
        // Two copies of one image are cooked once.
        if (list.find(line) != std::string::npos) {
            continue;
        }
        list += line;
        std::error_code ignored;
        if (std::filesystem::exists(folder / (to_cook.name + ".ktx2"), ignored)) {
            continue;
        }
        const core::Result<runtime::ImageData> decoded = runtime::decode_image(to_cook.image.file);
        if (!decoded.has_value()) {
            return fail(model_name,
                        std::format("'{}': {}", to_cook.image.name, decoded.error().message));
        }
        const std::vector<std::byte> png = tools::encode_png(
            decoded.value().width, decoded.value().height, decoded.value().pixels);
        if (png.empty() || !write_file(folder / (to_cook.name + ".png"), png)) {
            return fail(model_name,
                        std::format("can't write '{}' for cooking", to_cook.image.name));
        }
    }
    return write_file(folder / "images.txt", std::as_bytes(std::span(list)))
               ? 0
               : fail(model_name, "can't write the list of its images");
}

int pack_images(const std::filesystem::path& model_path, const std::filesystem::path& folder,
                const std::filesystem::path& output_path) {
    const std::string model_name = model_path.filename().string();
    const std::optional<std::vector<std::byte>> model = read_file(model_path);
    if (!model.has_value()) {
        return fail(model_name, "can't be read");
    }
    const core::Result<std::vector<ImageToCook>> images = images_to_cook(*model);
    if (!images.has_value()) {
        return fail(model_name, images.error().message);
    }
    std::vector<std::vector<std::byte>> files;
    std::vector<runtime::ImageReplacement> replacements;
    files.reserve(images.value().size());
    for (const ImageToCook& to_cook : images.value()) {
        std::optional<std::vector<std::byte>> ktx2 = read_file(folder / (to_cook.name + ".ktx2"));
        if (!ktx2.has_value()) {
            return fail(model_name, std::format("'{}' wasn't cooked", to_cook.image.name));
        }
        files.push_back(std::move(*ktx2));
        replacements.push_back(
            runtime::ImageReplacement{.view = to_cook.image.view, .ktx2 = files.back()});
    }
    const core::Result<std::vector<std::byte>> packed =
        runtime::replace_embedded_images(*model, replacements);
    if (!packed.has_value()) {
        return fail(model_name, packed.error().message);
    }
    return write_file(output_path, packed.value()) ? 0 : fail(model_name, "can't write the output");
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "images") {
        return write_images(argv[2], argv[3]);
    }
    if (argc == 5 && std::string_view(argv[1]) == "pack") {
        return pack_images(argv[2], argv[3], argv[4]);
    }
    if (argc < 5 || argc > 7) {
        std::fprintf(stderr, "Usage: dream_model_cook <model.glb> <model.lods> <dream.toml> "
                             "<windows|android|linux> [<model.clips> [<folder>]]\n"
                             "       dream_model_cook images <model.glb> <folder>\n"
                             "       dream_model_cook pack <model.glb> <folder> <cooked.glb>\n");
        return 2;
    }
    const std::filesystem::path model_path = argv[1];
    const std::filesystem::path output_path = argv[2];
    const std::optional<std::filesystem::path> clips_path =
        argc >= 6 ? std::optional<std::filesystem::path>(argv[5]) : std::nullopt;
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
    const std::filesystem::path folder =
        argc == 7 ? std::filesystem::path(argv[6]) : model_path.parent_path();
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
