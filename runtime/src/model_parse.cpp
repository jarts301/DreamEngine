// Reading glTF models and preparing their geometry: parsing, tangents and simpler versions
// (ADR 0032, 0033, 0036). Nothing here touches the GPU, so the model cook tool (ADR 0042) builds
// this same file to make levels of detail at build time; create_model_asset, in model_loader.cpp,
// sends a model to the GPU.

#include "dream/runtime/model.h"
#include "dream/runtime/texture.h"

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/math/matrix.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include <stb_image.h>

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

// Here rather than in texture.cpp, so the model cook tool, which builds this file, needs no KTX
// library.
bool is_ktx2(std::span<const std::byte> file) noexcept {
    constexpr std::array<unsigned char, 12> k_identifier{0xAB, 'K', 'T', 'X', ' ', '2',
                                                          '0', 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    return file.size() >= k_identifier.size() &&
           std::memcmp(file.data(), k_identifier.data(), k_identifier.size()) == 0;
}

namespace {

core::Error model_error(std::string message) {
    return core::Error{core::ErrorCode::ParseError, std::move(message)};
}

struct CgltfDeleter {
    void operator()(cgltf_data* data) const {
        cgltf_free(data);
    }
};

using GltfPointer = std::unique_ptr<cgltf_data, CgltfDeleter>;

// The most memory an image may take once decoded, as for cooked textures.
constexpr std::uint64_t k_most_image_bytes = std::uint64_t{512} * 1024 * 1024;
// Over that much in all, a model's images may take this many times what their files do. PNGs of real
// textures take a few times less than their pixels, and flat ones hundreds.
constexpr std::uint64_t k_most_image_growth = 256;

// The images the model has read.
struct KnownImages {
    // The model's own file, which embedded images are inside.
    std::span<const std::byte> model_file;
    // By their glTF image and whether it is read as colors.
    std::map<std::pair<const cgltf_image*, bool>, int> indices;
    std::uint64_t file_bytes = 0;
    std::uint64_t decoded_bytes = 0;
};

// Decodes an image once, however many materials use it the same way, and returns its index in
// `model.images`. A KTX2 image is kept as it is, to be transcoded once the device is known.
core::Result<int> add_image(const cgltf_image& image, bool color, ModelData& model,
                            KnownImages& known, const ModelFileReader& read_file) {
    if (const auto existing = known.indices.find({&image, color});
        existing != known.indices.end()) {
        return existing->second;
    }

    std::vector<std::byte> file;
    std::string own_file;
    std::uint64_t offset = 0;
    if (image.buffer_view != nullptr && image.buffer_view->buffer->data != nullptr) {
        const auto* const start = static_cast<const std::byte*>(image.buffer_view->buffer->data) +
                                  image.buffer_view->offset;
        file.assign(start, start + image.buffer_view->size);
        offset = static_cast<std::uint64_t>(start - known.model_file.data());
    } else if (image.uri != nullptr && std::string_view(image.uri).starts_with("data:")) {
        return model_error("Images in data URIs aren't supported; embed them or use files");
    } else if (image.uri != nullptr && read_file) {
        std::string path(image.uri);
        cgltf_decode_uri(path.data());
        path.resize(std::strlen(path.c_str()));
        core::Result<std::vector<std::byte>> read = read_file(path);
        if (!read.has_value()) {
            return core::Error{read.error().code,
                               std::format("The model's image '{}': {}", path, read.error().message)};
        }
        file = std::move(read).value();
        own_file = std::move(path);
    } else {
        return model_error("The model's image is in a file of its own, which can't be read here");
    }

    ImageData data;
    if (is_ktx2(file)) {
        data.ktx2 = std::move(file);
    } else {
        core::Result<ImageData> decoded = decode_image(file);
        if (!decoded.has_value()) {
            return decoded.error();
        }
        data = std::move(decoded).value();
        // Many images can be the same small part of the file.
        known.file_bytes += file.size();
        known.decoded_bytes += data.pixels.size();
        if (known.decoded_bytes > k_most_image_bytes &&
            known.decoded_bytes / k_most_image_growth > known.file_bytes) {
            return model_error("The model's images take far more memory than their files could hold");
        }
    }

    data.color = color;
    data.file = std::move(own_file);
    data.offset = offset;
    data.name = image.uri != nullptr  ? std::string(image.uri)
                : image.name != nullptr ? std::string(image.name)
                                        : std::format("image {}", model.images.size());
    const int index = static_cast<int>(model.images.size());
    model.images.push_back(std::move(data));
    known.indices.emplace(std::make_pair(&image, color), index);
    return index;
}

// The image a texture reads, or -1 for none. KHR_texture_basisu gives a texture a KTX2 image,
// preferred over its plain one.
core::Result<int> add_texture(const cgltf_texture_view& view, bool color, ModelData& model,
                              KnownImages& images, const ModelFileReader& read_file) {
    const cgltf_texture* const texture = view.texture;
    const cgltf_image* const source =
        texture == nullptr ? nullptr
        : texture->has_basisu && texture->basisu_image != nullptr ? texture->basisu_image
                                                                   : texture->image;
    if (source == nullptr) {
        if (texture != nullptr && texture->has_webp) {
            DREAM_LOG_WARNING("A material's texture is a WebP image, which isn't read, so the "
                              "material goes without it; export the model with PNG or JPEG images");
        }
        return -1;
    }
    if (view.texcoord != 0) {
        DREAM_LOG_WARNING("A material's texture uses texture coordinates {}, but only the first "
                          "set is read; it is read with those",
                          view.texcoord);
    }
    return add_image(*source, color, model, images, read_file);
}

core::Result<std::uint32_t> add_material(const cgltf_material* material, ModelData& model,
                                         std::map<const cgltf_material*, std::uint32_t>& known,
                                         KnownImages& images, const ModelFileReader& read_file) {
    if (const auto existing = known.find(material); existing != known.end()) {
        return existing->second;
    }

    // glTF's defaults, which a primitive without a material also gets: white, fully metallic and
    // fully rough.
    ModelMaterialData data;
    data.metallic = 1.0f;
    data.roughness = 1.0f;
    if (material != nullptr) {
        data.name = material->name != nullptr ? material->name : "";
        switch (material->alpha_mode) {
        case cgltf_alpha_mode_mask:
            data.alpha_mode = renderer::AlphaMode::Mask;
            break;
        case cgltf_alpha_mode_blend:
            data.alpha_mode = renderer::AlphaMode::Blend;
            break;
        default:
            data.alpha_mode = renderer::AlphaMode::Opaque;
            break;
        }
        data.alpha_cutoff = material->alpha_cutoff;
        data.double_sided = material->double_sided != 0;
        const auto texture = [&](const cgltf_texture_view& view, bool color,
                                 int& image) -> core::Result<void> {
            const core::Result<int> added = add_texture(view, color, model, images, read_file);
            if (!added.has_value()) {
                return added.error();
            }
            image = added.value();
            return {};
        };
        if (material->has_pbr_metallic_roughness) {
            const cgltf_pbr_metallic_roughness& pbr = material->pbr_metallic_roughness;
            data.base_color = core::Vec4{pbr.base_color_factor[0], pbr.base_color_factor[1],
                                         pbr.base_color_factor[2], pbr.base_color_factor[3]};
            data.metallic = pbr.metallic_factor;
            data.roughness = pbr.roughness_factor;
            if (auto added = texture(pbr.base_color_texture, true, data.image); !added.has_value()) {
                return added.error();
            }
            if (auto added = texture(pbr.metallic_roughness_texture, false,
                                     data.metallic_roughness_image);
                !added.has_value()) {
                return added.error();
            }
        }
        if (auto added = texture(material->normal_texture, false, data.normal_image);
            !added.has_value()) {
            return added.error();
        }
        data.normal_scale = data.normal_image >= 0 ? material->normal_texture.scale : 1.0f;
        if (auto added = texture(material->occlusion_texture, false, data.occlusion_image);
            !added.has_value()) {
            return added.error();
        }
        data.occlusion_strength = data.occlusion_image >= 0 ? material->occlusion_texture.scale
                                                            : 1.0f;
        if (auto added = texture(material->emissive_texture, true, data.emissive_image);
            !added.has_value()) {
            return added.error();
        }
        const float strength =
            material->has_emissive_strength ? material->emissive_strength.emissive_strength : 1.0f;
        data.emissive = core::Vec3{material->emissive_factor[0], material->emissive_factor[1],
                                   material->emissive_factor[2]} *
                        strength;
    }

    const auto index = static_cast<std::uint32_t>(model.materials.size());
    model.materials.push_back(data);
    known.emplace(material, index);
    return index;
}

// How a mesh's vertices are moved by a skeleton (ADR 0036): by its glTF skin's joints, or, for a
// mesh that hangs from a joint without a skin of its own, wholly by that one joint.
struct SkinBinding {
    // An index into ModelData::skins.
    std::int32_t skin = -1;
    // Whether the vertices name their joints themselves, as a glTF skin's do. Otherwise every
    // vertex follows `rigid_joint` of the skin alone.
    bool weighted = false;
    std::uint8_t rigid_joint = 0;
    std::size_t joint_count = 0;
};

// Four weights from 0 to 1 as bytes adding up to exactly 255, the largest taking any rounding.
std::array<std::uint8_t, 4> quantize_weights(std::array<float, 4> weights) {
    float total = 0.0f;
    for (float& weight : weights) {
        weight = std::max(weight, 0.0f);
        total += weight;
    }
    std::array<std::uint8_t, 4> bytes{};
    if (total <= 0.0f) {
        bytes[0] = 255;
        return bytes;
    }
    int sum = 0;
    std::size_t largest = 0;
    for (std::size_t index = 0; index < 4; ++index) {
        bytes[index] = static_cast<std::uint8_t>(std::lround(weights[index] / total * 255.0f));
        sum += bytes[index];
        if (weights[index] > weights[largest]) {
            largest = index;
        }
    }
    bytes[largest] = static_cast<std::uint8_t>(std::clamp(bytes[largest] + 255 - sum, 0, 255));
    return bytes;
}

// The model's shape keys that a mesh's targets are, by their names, made the first time.
std::vector<std::uint32_t> shape_keys_of(const cgltf_node& node, ModelData& model) {
    const cgltf_mesh& mesh = *node.mesh;
    const cgltf_size count = mesh.primitives_count > 0 ? mesh.primitives[0].targets_count : 0;
    std::vector<std::uint32_t> keys;
    for (cgltf_size target = 0; target < count; ++target) {
        const bool named = target < mesh.target_names_count &&
                           mesh.target_names[target] != nullptr &&
                           mesh.target_names[target][0] != '\0';
        const std::string name =
            named ? std::string(mesh.target_names[target]) : std::format("key {}", target);
        const auto found = std::ranges::find(model.shape_keys, name, &ModelShapeKey::name);
        keys.push_back(static_cast<std::uint32_t>(found - model.shape_keys.begin()));
        if (found == model.shape_keys.end()) {
            // A node's own weights go before its mesh's.
            const float weight = target < node.weights_count   ? node.weights[target]
                                 : target < mesh.weights_count ? mesh.weights[target]
                                                               : 0.0f;
            model.shape_keys.push_back(ModelShapeKey{.name = name, .weight = weight, .moves = {}});
        }
    }
    return keys;
}

// What a target's vertices move by, or an empty list where it has none of this kind.
std::vector<core::Vec3> target_moves(const cgltf_morph_target& target, cgltf_attribute_type type,
                                     std::size_t vertices) {
    std::vector<core::Vec3> moves;
    for (cgltf_size index = 0; index < target.attributes_count; ++index) {
        const cgltf_attribute& attribute = target.attributes[index];
        if (attribute.type != type || attribute.data->type != cgltf_type_vec3 ||
            attribute.data->count != vertices) {
            continue;
        }
        // At once, as Blender writes them sparsely, which cgltf reads in no other way.
        std::vector<cgltf_float> numbers(vertices * 3);
        if (cgltf_accessor_unpack_floats(attribute.data, numbers.data(), numbers.size()) !=
            numbers.size()) {
            break;
        }
        moves.reserve(vertices);
        for (std::size_t at = 0; at < numbers.size(); at += 3) {
            moves.push_back({numbers[at], numbers[at + 1], numbers[at + 2]});
        }
        break;
    }
    return moves;
}

// Reads a primitive's targets into the model's shape keys, for its vertices from `base` on, which
// are there already. Returns whether they move any.
bool add_targets(const cgltf_primitive& primitive, const core::Mat4& world,
                 const core::Mat4& normal_matrix, std::span<const std::uint32_t> keys,
                 const cgltf_accessor& normal, std::uint32_t base, ModelData& model) {
    const std::size_t count = model.vertices.size() - base;
    const auto finite = [](core::Vec3 value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    bool any = false;
    for (std::size_t index = 0; index < std::min(keys.size(), primitive.targets_count); ++index) {
        const cgltf_morph_target& target = primitive.targets[index];
        const auto positions = target_moves(target, cgltf_attribute_type_position, count);
        const auto normals = target_moves(target, cgltf_attribute_type_normal, count);
        const auto tangents = target_moves(target, cgltf_attribute_type_tangent, count);
        std::vector<shape_keys::Move>& moves = model.shape_keys[keys[index]].moves;
        for (std::size_t vertex = 0; vertex < count; ++vertex) {
            shape_keys::Move move{.vertex = base + static_cast<std::uint32_t>(vertex)};
            if (vertex < positions.size()) {
                move.position = core::transform_direction(world, positions[vertex]);
            }
            const ModelVertex& rest = model.vertices[move.vertex];
            if (vertex < normals.size() && core::length(normals[vertex]) > 0.0f) {
                // From the normal at rest to the whole key's, both as long as the model has them.
                std::array<cgltf_float, 3> n{};
                cgltf_accessor_read_float(&normal, vertex, n.data(), 3);
                const core::Vec3 whole = core::transform_direction(
                    normal_matrix, core::Vec3{n[0], n[1], n[2]} + normals[vertex]);
                if (core::length(whole) > 1e-6f) {
                    move.normal = core::normalized(whole) - rest.normal;
                }
            }
            if (vertex < tangents.size() && rest.tangent.w != 0.0f) {
                const core::Vec3 tangent{rest.tangent.x, rest.tangent.y, rest.tangent.z};
                const core::Vec3 whole =
                    tangent + core::transform_direction(world, tangents[vertex]);
                if (core::length(whole) > 1e-6f) {
                    move.tangent = core::normalized(whole) - tangent;
                }
            }
            // Exporters write a zero, or nearly, for each vertex that a key leaves alone.
            constexpr float k_still = 1e-6f;
            if (!finite(move.position) || !finite(move.normal) || !finite(move.tangent) ||
                (core::length(move.position) < k_still && core::length(move.normal) < 1e-4f &&
                 core::length(move.tangent) < 1e-4f)) {
                continue;
            }
            moves.push_back(move);
            any = true;
        }
    }
    return any;
}

core::Result<void> add_primitive(const cgltf_primitive& primitive, const core::Mat4& world,
                                 const core::Mat4& normal_matrix, const SkinBinding& binding,
                                 std::span<const std::uint32_t> shape_keys, ModelData& model,
                                 std::map<const cgltf_material*, std::uint32_t>& materials,
                                 KnownImages& images, const ModelFileReader& read_file) {
    if (primitive.type != cgltf_primitive_type_triangles) {
        return model_error("Only triangles are supported");
    }

    const cgltf_accessor* position = nullptr;
    const cgltf_accessor* normal = nullptr;
    const cgltf_accessor* uv = nullptr;
    const cgltf_accessor* tangent = nullptr;
    const cgltf_accessor* joints = nullptr;
    const cgltf_accessor* weights = nullptr;
    const cgltf_accessor* color = nullptr;
    for (cgltf_size index = 0; index < primitive.attributes_count; ++index) {
        const cgltf_attribute& attribute = primitive.attributes[index];
        if (attribute.type == cgltf_attribute_type_position) {
            position = attribute.data;
        } else if (attribute.type == cgltf_attribute_type_normal) {
            normal = attribute.data;
        } else if (attribute.type == cgltf_attribute_type_texcoord && attribute.index == 0) {
            uv = attribute.data;
        } else if (attribute.type == cgltf_attribute_type_tangent) {
            tangent = attribute.data;
        } else if (attribute.type == cgltf_attribute_type_joints && attribute.index == 0) {
            joints = attribute.data;
        } else if (attribute.type == cgltf_attribute_type_weights && attribute.index == 0) {
            weights = attribute.data;
        } else if (attribute.type == cgltf_attribute_type_color && attribute.index == 0) {
            color = attribute.data;
        }
    }
    if (binding.weighted && (joints == nullptr || weights == nullptr)) {
        return model_error("A skinned mesh has no JOINTS_0 and WEIGHTS_0");
    }
    if (position == nullptr) {
        return model_error("A mesh has no positions");
    }
    if (normal == nullptr) {
        return model_error("A mesh has no normals, so export it with normals enabled");
    }

    if (model.vertices.size() + position->count > std::numeric_limits<std::uint32_t>::max()) {
        return model_error("The model has too many vertices");
    }
    // Tangents move with the surface, and a mirroring transform turns their bitangents around.
    const core::Vec3 x_axis{world.columns[0].x, world.columns[0].y, world.columns[0].z};
    const core::Vec3 y_axis{world.columns[1].x, world.columns[1].y, world.columns[1].z};
    const core::Vec3 z_axis{world.columns[2].x, world.columns[2].y, world.columns[2].z};
    const float handedness = core::dot(core::cross(x_axis, y_axis), z_axis) < 0.0f ? -1.0f : 1.0f;

    const auto base = static_cast<std::uint32_t>(model.vertices.size());
    for (cgltf_size index = 0; index < position->count; ++index) {
        std::array<cgltf_float, 3> p{};
        std::array<cgltf_float, 3> n{};
        std::array<cgltf_float, 2> t{};
        std::array<cgltf_float, 4> tangent_value{};
        cgltf_accessor_read_float(position, index, p.data(), 3);
        cgltf_accessor_read_float(normal, index, n.data(), 3);
        if (uv != nullptr) {
            cgltf_accessor_read_float(uv, index, t.data(), 2);
        }
        core::Vec4 world_tangent;
        if (tangent != nullptr) {
            cgltf_accessor_read_float(tangent, index, tangent_value.data(), 4);
            const core::Vec3 moved = core::transform_direction(
                world, core::Vec3{tangent_value[0], tangent_value[1], tangent_value[2]});
            if (core::length(moved) > 0.0f) {
                const core::Vec3 unit = core::normalized(moved);
                world_tangent = core::Vec4{unit.x, unit.y, unit.z,
                                           (tangent_value[3] < 0.0f ? -1.0f : 1.0f) * handedness};
            }
        }
        ModelVertex vertex{
            .position = core::transform_point(world, core::Vec3{p[0], p[1], p[2]}),
            .normal = core::normalized(
                core::transform_direction(normal_matrix, core::Vec3{n[0], n[1], n[2]})),
            .uv = core::Vec2{t[0], t[1]},
            .tangent = world_tangent,
        };
        if (binding.weighted) {
            std::array<cgltf_uint, 4> joint{};
            std::array<cgltf_float, 4> weight{};
            cgltf_accessor_read_uint(joints, index, joint.data(), 4);
            cgltf_accessor_read_float(weights, index, weight.data(), 4);
            for (std::size_t slot = 0; slot < 4; ++slot) {
                if (weight[slot] > 0.0f && joint[slot] >= binding.joint_count) {
                    return model_error(std::format(
                        "A skinned vertex names joint {}, but its skin has {}", joint[slot],
                        binding.joint_count));
                }
                vertex.joints[slot] =
                    weight[slot] > 0.0f ? static_cast<std::uint8_t>(joint[slot]) : std::uint8_t{0};
            }
            vertex.weights = quantize_weights(weight);
        } else if (binding.skin >= 0) {
            vertex.joints = {binding.rigid_joint, 0, 0, 0};
            vertex.weights = {255, 0, 0, 0};
        } else {
            // The bytes for the joints hold the vertex's color, for games' material shaders.
            std::array<cgltf_float, 4> value{1.0f, 1.0f, 1.0f, 1.0f};
            if (color != nullptr) {
                cgltf_accessor_read_float(color, index, value.data(), 4);
            }
            for (std::size_t channel = 0; channel < 4; ++channel) {
                vertex.joints[channel] = static_cast<std::uint8_t>(
                    std::lround(std::clamp(value[channel], 0.0f, 1.0f) * 255.0f));
            }
        }
        model.vertices.push_back(vertex);
    }

    core::Result<std::uint32_t> material =
        add_material(primitive.material, model, materials, images, read_file);
    if (!material.has_value()) {
        return material.error();
    }

    ModelPart part;
    part.first_index = static_cast<std::uint32_t>(model.indices.size());
    part.material = material.value();
    part.skin = binding.skin;
    part.reshapes = add_targets(primitive, world, normal_matrix, shape_keys, *normal, base, model);
    if (primitive.indices != nullptr) {
        part.index_count = static_cast<std::uint32_t>(primitive.indices->count);
        for (cgltf_size index = 0; index < primitive.indices->count; ++index) {
            model.indices.push_back(
                base + static_cast<std::uint32_t>(cgltf_accessor_read_index(primitive.indices, index)));
        }
    } else {
        part.index_count = static_cast<std::uint32_t>(position->count);
        for (cgltf_size index = 0; index < position->count; ++index) {
            model.indices.push_back(base + static_cast<std::uint32_t>(index));
        }
    }
    model.parts.push_back(part);
    return {};
}

core::Mat4 node_local(const cgltf_node& node) {
    std::array<cgltf_float, 16> values{};
    cgltf_node_transform_local(&node, values.data());
    core::Mat4 local;
    std::memcpy(&local, values.data(), sizeof(local));
    return local;
}

core::Mat4 node_world(const cgltf_node& node) {
    std::array<cgltf_float, 16> values{};
    cgltf_node_transform_world(&node, values.data());
    core::Mat4 world;
    std::memcpy(&world, values.data(), sizeof(world));
    return world;
}

// Translation, rotation and scale from a matrix without shear.
animation::JointTransform decompose(const core::Mat4& matrix) {
    animation::JointTransform result;
    result.translation = core::Vec3{matrix.columns[3].x, matrix.columns[3].y, matrix.columns[3].z};
    std::array<core::Vec3, 3> axes{};
    for (std::size_t column = 0; column < 3; ++column) {
        axes[column] = core::Vec3{matrix.columns[column].x, matrix.columns[column].y,
                                  matrix.columns[column].z};
    }
    result.scale = core::Vec3{core::length(axes[0]), core::length(axes[1]), core::length(axes[2])};
    // A mirroring matrix keeps its mirror in the scale.
    if (core::dot(core::cross(axes[0], axes[1]), axes[2]) < 0.0f) {
        result.scale.x = -result.scale.x;
    }
    const auto unit = [](core::Vec3 axis, float scale) {
        return axis * (1.0f / (scale != 0.0f ? scale : 1.0f));
    };
    const core::Vec3 x = unit(axes[0], result.scale.x);
    const core::Vec3 y = unit(axes[1], result.scale.y);
    const core::Vec3 z = unit(axes[2], result.scale.z);
    // The rotation matrix's quaternion, from its largest diagonal term.
    core::Quat q;
    const float trace = x.x + y.y + z.z;
    if (trace > 0.0f) {
        const float root = std::sqrt(trace + 1.0f) * 2.0f;
        q = core::Quat{(y.z - z.y) / root, (z.x - x.z) / root, (x.y - y.x) / root, 0.25f * root};
    } else if (x.x > y.y && x.x > z.z) {
        const float root = std::sqrt(1.0f + x.x - y.y - z.z) * 2.0f;
        q = core::Quat{0.25f * root, (y.x + x.y) / root, (z.x + x.z) / root, (y.z - z.y) / root};
    } else if (y.y > z.z) {
        const float root = std::sqrt(1.0f + y.y - x.x - z.z) * 2.0f;
        q = core::Quat{(y.x + x.y) / root, 0.25f * root, (z.y + y.z) / root, (z.x - x.z) / root};
    } else {
        const float root = std::sqrt(1.0f + z.z - x.x - y.y) * 2.0f;
        q = core::Quat{(z.x + x.z) / root, (z.y + y.z) / root, 0.25f * root, (x.y - y.x) / root};
    }
    result.rotation = core::normalized(q);
    return result;
}

// The skeleton of a glTF file's skins: every joint, and every node above one.
struct SkeletonNodes {
    std::map<const cgltf_node*, std::uint32_t> index;
    std::vector<const cgltf_node*> nodes;
};

SkeletonNodes collect_skeleton(const cgltf_data& gltf, ModelData& model) {
    SkeletonNodes skeleton;
    const auto add = [&](const cgltf_node* node) {
        // Ancestors first, so each joint's parent already has its index.
        std::vector<const cgltf_node*> chain;
        for (const cgltf_node* at = node; at != nullptr && !skeleton.index.contains(at);
             at = at->parent) {
            chain.push_back(at);
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            skeleton.index.emplace(*it, static_cast<std::uint32_t>(skeleton.nodes.size()));
            skeleton.nodes.push_back(*it);
        }
    };
    for (cgltf_size skin = 0; skin < gltf.skins_count; ++skin) {
        for (cgltf_size joint = 0; joint < gltf.skins[skin].joints_count; ++joint) {
            add(gltf.skins[skin].joints[joint]);
        }
    }
    for (const cgltf_node* node : skeleton.nodes) {
        model.skeleton.parents.push_back(
            node->parent != nullptr && skeleton.index.contains(node->parent)
                ? static_cast<std::int32_t>(skeleton.index.at(node->parent))
                : -1);
        model.skeleton.rest_pose.push_back(decompose(node_local(*node)));
        model.skeleton.names.emplace_back(node->name != nullptr ? node->name : "");
    }
    return skeleton;
}

// The nearest node at or above `node` that is in the skeleton, if any.
const cgltf_node* skeleton_ancestor(const cgltf_node* node, const SkeletonNodes& skeleton) {
    for (const cgltf_node* at = node; at != nullptr; at = at->parent) {
        if (skeleton.index.contains(at)) {
            return at;
        }
    }
    return nullptr;
}

// A sampler's keys, interpolated linearly as the animation module does: glTF's step keys become
// pairs of keys a moment apart, and cubic-spline ones are sampled along their curve. For shape
// keys, whose values are numbers, `of` are side by side for each time, and `which` is the one to
// read.
template <typename Value, std::size_t Components> std::vector<animation::Key<Value>>
read_keys(const cgltf_animation_sampler& sampler, cgltf_size of = 1, cgltf_size which = 0) {
    const cgltf_size count = sampler.input->count;
    const bool cubic = sampler.interpolation == cgltf_interpolation_type_cubic_spline;
    const auto value_at = [&](cgltf_size key, cgltf_size part) -> Value {
        std::array<cgltf_float, 4> raw{};
        cgltf_accessor_read_float(sampler.output, (cubic ? key * 3 + part : key) * of + which,
                                  raw.data(), Components);
        if constexpr (Components == 1) {
            return raw[0];
        } else if constexpr (Components == 4) {
            return Value{raw[0], raw[1], raw[2], raw[3]};
        } else {
            return Value{raw[0], raw[1], raw[2]};
        }
    };
    const auto time_at = [&](cgltf_size key) {
        cgltf_float time = 0.0f;
        cgltf_accessor_read_float(sampler.input, key, &time, 1);
        return time;
    };
    const auto finish = [](Value value) {
        if constexpr (Components == 4) {
            return core::normalized(value);
        } else {
            return value;
        }
    };

    std::vector<animation::Key<Value>> keys;
    for (cgltf_size key = 0; key < count; ++key) {
        const float time = time_at(key);
        const Value value = value_at(key, cubic ? 1 : 0);
        keys.push_back({time, finish(value)});
        if (key + 1 >= count) {
            break;
        }
        const float next = time_at(key + 1);
        if (sampler.interpolation == cgltf_interpolation_type_step) {
            keys.push_back({std::max(time, next - std::min(1e-4f, (next - time) * 0.5f)),
                            finish(value)});
        } else if (cubic) {
            // Hermite steps between this key and the next.
            constexpr int k_steps = 8;
            const float span = next - time;
            const Value next_value = value_at(key + 1, 1);
            const Value out_tangent = value_at(key, 2);
            const Value in_tangent = value_at(key + 1, 0);
            for (int step = 1; step < k_steps; ++step) {
                const float t = static_cast<float>(step) / static_cast<float>(k_steps);
                const float t2 = t * t;
                const float t3 = t2 * t;
                const float a = 2.0f * t3 - 3.0f * t2 + 1.0f;
                const float b = (t3 - 2.0f * t2 + t) * span;
                const float c = -2.0f * t3 + 3.0f * t2;
                const float d = (t3 - t2) * span;
                Value mixed;
                if constexpr (Components == 4) {
                    mixed = Value{a * value.x + b * out_tangent.x + c * next_value.x + d * in_tangent.x,
                                  a * value.y + b * out_tangent.y + c * next_value.y + d * in_tangent.y,
                                  a * value.z + b * out_tangent.z + c * next_value.z + d * in_tangent.z,
                                  a * value.w + b * out_tangent.w + c * next_value.w + d * in_tangent.w};
                } else {
                    mixed = value * a + out_tangent * b + next_value * c + in_tangent * d;
                }
                keys.push_back({time + span * t, finish(mixed)});
            }
        }
    }
    return keys;
}

// Each glTF animation that moves the skeleton or shows shape keys, as keys per skeleton joint and
// per shape key. `shape_keys` has those of each mesh.
void read_clips(const cgltf_data& gltf, const SkeletonNodes& skeleton,
                const std::map<const cgltf_mesh*, std::vector<std::uint32_t>>& shape_keys,
                ModelData& model) {
    for (cgltf_size index = 0; index < gltf.animations_count; ++index) {
        const cgltf_animation& source = gltf.animations[index];
        ModelClip clip;
        clip.name = source.name != nullptr && source.name[0] != '\0'
                        ? std::string(source.name)
                        : std::format("animation {}", index);
        clip.tracks.resize(skeleton.nodes.size());
        bool moves = false;
        for (cgltf_size channel = 0; channel < source.channels_count; ++channel) {
            const cgltf_animation_channel& target = source.channels[channel];
            if (target.target_path == cgltf_animation_path_type_weights) {
                const auto keys = target.target_node != nullptr
                                      ? shape_keys.find(target.target_node->mesh)
                                      : shape_keys.end();
                if (keys == shape_keys.end() || target.sampler == nullptr ||
                    target.sampler->input == nullptr || target.sampler->input->count == 0) {
                    continue;
                }
                const std::size_t count = keys->second.size();
                for (std::size_t which = 0; which < count; ++which) {
                    const std::uint32_t key = keys->second[which];
                    // Of meshes that share a key, such as a head and its teeth, the first's counts.
                    if (std::ranges::find(clip.shape_tracks, key, &ShapeKeyTrack::key) !=
                        clip.shape_tracks.end()) {
                        continue;
                    }
                    ShapeKeyTrack track{.key = key,
                                        .keys = read_keys<float, 1>(*target.sampler, count, which)};
                    clip.duration = std::max(clip.duration, track.keys.back().time);
                    // Blender writes every key of a mesh, also those that the clip leaves at rest.
                    const float rest = model.shape_keys[key].weight;
                    if (std::ranges::any_of(track.keys, [rest](const animation::Key<float>& at) {
                            return at.value != rest;
                        })) {
                        clip.shape_tracks.push_back(std::move(track));
                    }
                    moves = true;
                }
                continue;
            }
            const auto joint = skeleton.index.find(target.target_node);
            if (joint == skeleton.index.end() || target.sampler == nullptr ||
                target.sampler->input == nullptr || target.sampler->input->count == 0) {
                continue;
            }
            animation::JointTrack& track = clip.tracks[joint->second];
            float last = 0.0f;
            switch (target.target_path) {
            case cgltf_animation_path_type_translation:
                track.translations = read_keys<core::Vec3, 3>(*target.sampler);
                last = track.translations.back().time;
                break;
            case cgltf_animation_path_type_rotation:
                track.rotations = read_keys<core::Quat, 4>(*target.sampler);
                last = track.rotations.back().time;
                break;
            case cgltf_animation_path_type_scale:
                track.scales = read_keys<core::Vec3, 3>(*target.sampler);
                last = track.scales.back().time;
                break;
            default:
                continue;
            }
            moves = true;
            clip.duration = std::max(clip.duration, last);
        }
        if (!moves) {
            continue;
        }
        // A clip of one moment still lasts a frame.
        clip.duration = std::max(clip.duration, 1.0f / 60.0f);
        model.clips.push_back(std::move(clip));
    }
}

// Whether a PNG has all of a block it says is there: stb_image makes room for one before reading it.
// Each is its length, its kind, that many bytes and a checksum, after a signature of 8 bytes.
bool png_cut_short(std::span<const std::byte> file) {
    constexpr std::size_t k_signature = 8;
    constexpr std::size_t k_header = 8;
    constexpr std::size_t k_checksum = 4;
    for (std::size_t at = k_signature; at + k_header <= file.size();) {
        std::size_t length = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            length = length << 8U | std::to_integer<std::size_t>(file[at + index]);
        }
        const bool last = std::memcmp(file.data() + at + 4, "IEND", 4) == 0;
        if (last) {
            return false;
        }
        at += k_header;
        if (length > file.size() - at) {
            return true;
        }
        at += length + k_checksum;
    }
    return false;
}

// Whether a JPEG goes over its pixels more often than any real one. Each scan starts with these two
// bytes, which its compressed data never has, and takes time for the whole image however short it is.
bool too_many_scans(std::span<const std::byte> file) {
    constexpr std::size_t k_most_scans = 200; // Encoders write about ten.
    std::size_t scans = 0;
    for (std::size_t at = 0; at + 1 < file.size(); ++at) {
        if (file[at] == std::byte{0xff} && file[at + 1] == std::byte{0xda}) {
            ++scans;
        }
    }
    return scans > k_most_scans;
}

} // namespace

core::Result<ImageData> decode_image(std::span<const std::byte> file) {
    if (file.empty() || file.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return model_error("The image file is empty or too large");
    }

    const auto* const bytes = reinterpret_cast<const stbi_uc*>(file.data());
    const int length = static_cast<int>(file.size());
    int width = 0;
    int height = 0;
    int channels = 0;
    // The size it claims, before making room for it: a file of a few hundred bytes can claim any.
    if (stbi_info_from_memory(bytes, length, &width, &height, &channels) == 0) {
        return model_error(std::format("Could not read an image: {}", stbi_failure_reason()));
    }
    const std::uint64_t claimed =
        static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
    if (claimed * 4 > k_most_image_bytes) {
        return model_error("Could not read an image: it takes more than 512 MB of memory");
    }
    // stb_image reads a JPEG that ends early as if zeros followed. Each block of 8x8 pixels takes at
    // least a bit, so one with fewer isn't whole. What isn't a PNG is a JPEG, the only other kind
    // read, though its first bytes can differ from most.
    const bool png = file[0] == std::byte{0x89};
    if (png ? png_cut_short(file) : claimed / (std::uint64_t{64} * 8) > file.size()) {
        return model_error("Could not read an image: it is cut short");
    }
    if (!png && too_many_scans(file)) {
        return model_error("Could not read an image: it has too many scans");
    }
    stbi_uc* const pixels = stbi_load_from_memory(bytes, length, &width, &height, &channels, 4);
    if (pixels == nullptr) {
        return model_error(std::format("Could not read an image: {}", stbi_failure_reason()));
    }

    const std::size_t size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    const auto* const start = reinterpret_cast<const std::byte*>(pixels);
    ImageData image{static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                    std::vector<std::byte>(start, start + size), {}};
    stbi_image_free(pixels);
    return image;
}

core::Result<ModelData> parse_glb(std::span<const std::byte> file,
                                  const ModelFileReader& read_file) {
    cgltf_options options{};
    options.type = cgltf_file_type_glb;

    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, file.data(), file.size(), &raw) != cgltf_result_success) {
        return model_error("The file is not a valid .glb model");
    }
    const GltfPointer gltf(raw);

    if (cgltf_load_buffers(&options, gltf.get(), nullptr) != cgltf_result_success) {
        return model_error("The model's data must be embedded in the .glb file");
    }
    if (cgltf_validate(gltf.get()) != cgltf_result_success) {
        return model_error("The model's contents are inconsistent");
    }
    // cgltf multiplies counts without looking for overflow, and what it doesn't check is checked
    // here, so no index below reaches past an accessor's end (ADR 0139).
    for (cgltf_size index = 0; index < gltf->accessors_count; ++index) {
        if (gltf->accessors[index].count > std::numeric_limits<std::uint32_t>::max()) {
            return model_error("The model has too many of something: more than 32 bits count");
        }
    }
    for (cgltf_size index = 0; index < gltf->skins_count; ++index) {
        const cgltf_skin& skin = gltf->skins[index];
        if (skin.inverse_bind_matrices != nullptr &&
            skin.inverse_bind_matrices->count < skin.joints_count) {
            return model_error("A skin has fewer inverse bind matrices than joints");
        }
    }

    ModelData model;
    std::map<const cgltf_material*, std::uint32_t> materials;
    KnownImages images{.model_file = file};

    // The skeleton, and each glTF skin as one of ours (ADR 0036).
    const SkeletonNodes skeleton = collect_skeleton(*gltf, model);
    for (cgltf_size index = 0; index < gltf->skins_count; ++index) {
        const cgltf_skin& source = gltf->skins[index];
        if (source.joints_count > renderer::k_max_joints) {
            return model_error(std::format("A skin has {} joints, and at most {} are supported",
                                           source.joints_count, renderer::k_max_joints));
        }
        ModelSkin skin;
        for (cgltf_size joint = 0; joint < source.joints_count; ++joint) {
            skin.joints.push_back(skeleton.index.at(source.joints[joint]));
            core::Mat4 inverse_bind;
            if (source.inverse_bind_matrices != nullptr) {
                cgltf_accessor_read_float(source.inverse_bind_matrices, joint,
                                          &inverse_bind.columns[0].x, 16);
            }
            skin.inverse_bind.push_back(inverse_bind);
        }
        model.skins.push_back(std::move(skin));
    }
    // Meshes without a skin of their own that hang from a joint, such as a sword in a hand, follow
    // it wholly, through one more skin of those joints, bound as they rest.
    std::optional<std::size_t> rigid_skin;
    const std::vector<core::Mat4> rest = rest_model_space(model.skeleton);
    const auto rigid_joint = [&](const cgltf_node* joint) -> std::optional<std::uint8_t> {
        if (!rigid_skin.has_value()) {
            rigid_skin = model.skins.size();
            model.skins.emplace_back();
        }
        ModelSkin& skin = model.skins[*rigid_skin];
        const std::uint32_t index = skeleton.index.at(joint);
        const auto found = std::ranges::find(skin.joints, index);
        if (found != skin.joints.end()) {
            return static_cast<std::uint8_t>(found - skin.joints.begin());
        }
        if (skin.joints.size() >= renderer::k_max_joints) {
            return std::nullopt;
        }
        skin.joints.push_back(index);
        skin.inverse_bind.push_back(core::inverse(rest[index]).value_or(core::Mat4{}));
        return static_cast<std::uint8_t>(skin.joints.size() - 1);
    };

    std::map<const cgltf_mesh*, std::vector<std::uint32_t>> shape_keys;
    for (cgltf_size node_index = 0; node_index < gltf->nodes_count; ++node_index) {
        const cgltf_node& node = gltf->nodes[node_index];
        if (node.mesh == nullptr) {
            continue;
        }
        const std::vector<std::uint32_t> keys = shape_keys_of(node, model);
        if (!keys.empty()) {
            shape_keys.insert_or_assign(node.mesh, keys);
        }

        // A skinned mesh is in its own space, which its skin's inverse bind matrices start from,
        // and glTF ignores its node's transform. Other meshes are moved into the model's space.
        SkinBinding binding;
        core::Mat4 world;
        if (node.skin != nullptr) {
            binding.skin = static_cast<std::int32_t>(node.skin - gltf->skins);
            binding.weighted = true;
            binding.joint_count = node.skin->joints_count;
        } else {
            world = node_world(node);
            if (const cgltf_node* joint = skeleton_ancestor(&node, skeleton); joint != nullptr) {
                const std::optional<std::uint8_t> index = rigid_joint(joint);
                if (!index.has_value()) {
                    return model_error(std::format("More than {} joints carry meshes",
                                                   renderer::k_max_joints));
                }
                binding.skin = static_cast<std::int32_t>(*rigid_skin);
                binding.rigid_joint = *index;
            }
        }

        // Normals need the inverse transpose, so that non-uniform scale doesn't skew them.
        const std::optional<core::Mat4> inverted = core::inverse(world);
        const core::Mat4 normal_matrix = inverted.has_value() ? core::transpose(*inverted) : world;

        for (cgltf_size index = 0; index < node.mesh->primitives_count; ++index) {
            if (core::Result<void> added =
                    add_primitive(node.mesh->primitives[index], world, normal_matrix, binding, keys,
                                  model, materials, images, read_file);
                !added.has_value()) {
                return added.error();
            }
        }
    }
    if (!model.skeleton.parents.empty() || !shape_keys.empty()) {
        read_clips(*gltf, skeleton, shape_keys, model);
    }

    if (model.parts.empty()) {
        return model_error("The model has no meshes");
    }
    return model;
}

core::Result<void> generate_tangents(ModelData& data,
                                     tangent_generator::TangentGenerator& generator) {
    // Each vertex made below, and the one it is a copy of.
    std::map<std::uint32_t, std::vector<std::uint32_t>> copied;
    for (const ModelPart& part : data.parts) {
        if (part.material >= data.materials.size() ||
            data.materials[part.material].normal_image < 0 ||
            std::size_t{part.first_index} + part.index_count > data.indices.size()) {
            continue;
        }
        const std::span<std::uint32_t> indices =
            std::span(data.indices).subspan(part.first_index, part.index_count);
        // A part whose file gave tangents keeps them.
        const bool has_tangents = std::ranges::any_of(indices, [&](std::uint32_t index) {
            return index < data.vertices.size() && data.vertices[index].tangent.w != 0.0f;
        });
        if (has_tangents) {
            continue;
        }

        const core::Result<std::vector<core::Vec4>> generated =
            generator.generate(tangent_generator::Request{
                // Again for each part, since earlier parts may have added vertices.
                .vertices = std::as_bytes(std::span(data.vertices)),
                .stride = sizeof(ModelVertex),
                .position_offset = offsetof(ModelVertex, position),
                .normal_offset = offsetof(ModelVertex, normal),
                .uv_offset = offsetof(ModelVertex, uv),
                .indices = indices,
            });
        if (!generated.has_value()) {
            return generated.error();
        }
        const std::vector<core::Vec4>& tangents = generated.value();
        if (tangents.size() != indices.size()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The tangent generator gave the wrong number of tangents"};
        }

        // Each corner's vertex takes its tangent. A vertex that already has a different one, on a
        // seam of the texture, is copied for this corner, or a copy made earlier is reused.
        const auto same = [](const core::Vec4& a, const core::Vec4& b) {
            return a.w == b.w && core::dot(core::Vec3{a.x, a.y, a.z}, core::Vec3{b.x, b.y, b.z}) >
                                     0.999f;
        };
        std::map<std::uint32_t, std::vector<std::uint32_t>> copies;
        for (std::size_t corner = 0; corner < indices.size(); ++corner) {
            const core::Vec4& tangent = tangents[corner];
            std::uint32_t& index = indices[corner];
            ModelVertex& vertex = data.vertices[index];
            if (vertex.tangent.w == 0.0f) {
                vertex.tangent = tangent;
                continue;
            }
            if (same(vertex.tangent, tangent)) {
                continue;
            }
            std::vector<std::uint32_t>& made = copies[index];
            const auto found = std::ranges::find_if(made, [&](std::uint32_t copy) {
                return same(data.vertices[copy].tangent, tangent);
            });
            if (found != made.end()) {
                index = *found;
                continue;
            }
            if (data.vertices.size() >= std::numeric_limits<std::uint32_t>::max()) {
                return model_error("The model has too many vertices");
            }
            ModelVertex copy = data.vertices[index];
            copy.tangent = tangent;
            const auto copy_index = static_cast<std::uint32_t>(data.vertices.size());
            data.vertices.push_back(copy);
            made.push_back(copy_index);
            copied[index].push_back(copy_index);
            index = copy_index;
        }
    }
    // Shape keys move the copies as they do the vertices.
    for (ModelShapeKey& key : data.shape_keys) {
        const std::size_t count = copied.empty() ? 0 : key.moves.size();
        for (std::size_t at = 0; at < count; ++at) {
            if (const auto found = copied.find(key.moves[at].vertex); found != copied.end()) {
                for (const std::uint32_t copy : found->second) {
                    shape_keys::Move move = key.moves[at];
                    move.vertex = copy;
                    key.moves.push_back(move);
                }
            }
        }
    }
    return {};
}

core::Result<void> make_clusters(ModelData& data, mesh_clusterer::MeshClusterer& clusterer,
                                 std::uint32_t min_triangles) {
    using Element = std::array<std::uint32_t, 4>;
    data.clusters = {};
    std::vector<Element> clusters;
    std::vector<std::uint32_t> vertices;
    std::vector<std::uint32_t> triangles;
    for (ModelPart& part : data.parts) {
        part.first_cluster = 0;
        part.cluster_count = 0;
        if (part.skin >= 0 || part.reshapes || part.index_count / 3 < min_triangles ||
            std::size_t{part.first_index} + part.index_count > data.indices.size()) {
            continue;
        }
        const core::Result<mesh_clusterer::Clusters> made =
            clusterer.cluster(mesh_clusterer::Request{
                .vertices = std::as_bytes(std::span(data.vertices)),
                .stride = sizeof(ModelVertex),
                .indices = std::span(data.indices).subspan(part.first_index, part.index_count),
            });
        if (!made.has_value()) {
            return made.error();
        }
        part.first_cluster = static_cast<std::uint32_t>(clusters.size() / 3);
        part.cluster_count = static_cast<std::uint32_t>(made.value().clusters.size());
        const auto first_vertex = static_cast<std::uint32_t>(vertices.size());
        const auto first_triangle = static_cast<std::uint32_t>(triangles.size());
        for (const mesh_clusterer::Cluster& cluster : made.value().clusters) {
            const auto bits = [](float value) { return std::bit_cast<std::uint32_t>(value); };
            clusters.push_back({bits(cluster.center.x), bits(cluster.center.y),
                                bits(cluster.center.z), bits(cluster.radius)});
            clusters.push_back({bits(cluster.facing.x), bits(cluster.facing.y),
                                bits(cluster.facing.z), bits(cluster.cutoff)});
            clusters.push_back({first_vertex + cluster.first_vertex,
                                first_triangle + cluster.first_triangle, cluster.vertex_count,
                                cluster.triangle_count});
        }
        vertices.insert(vertices.end(), made.value().vertices.begin(), made.value().vertices.end());
        for (const std::array<std::uint8_t, 3>& triangle : made.value().triangles) {
            triangles.push_back(std::uint32_t{triangle[0]} | std::uint32_t{triangle[1]} << 8 |
                                std::uint32_t{triangle[2]} << 16);
        }
    }
    if (clusters.empty()) {
        return {};
    }
    // Four numbers to an element, the last filled up.
    const auto append = [&](std::vector<std::uint32_t>& numbers) {
        const auto at = static_cast<std::uint32_t>(data.clusters.data.size());
        numbers.resize((numbers.size() + 3) / 4 * 4);
        for (std::size_t number = 0; number < numbers.size(); number += 4) {
            data.clusters.data.push_back(
                {numbers[number], numbers[number + 1], numbers[number + 2], numbers[number + 3]});
        }
        return at;
    };
    data.clusters.data = std::move(clusters);
    data.clusters.vertices_at = append(vertices);
    data.clusters.triangles_at = append(triangles);
    return {};
}

core::Result<void> generate_lods(ModelData& data, mesh_simplifier::MeshSimplifier& simplifier,
                                 const LodOptions& options) {
    const std::span<const std::byte> vertices = std::as_bytes(std::span(data.vertices));
    for (ModelPart& part : data.parts) {
        part.lods.clear();
        if (part.index_count < options.min_triangles * 3 ||
            std::size_t{part.first_index} + part.index_count > data.indices.size()) {
            continue;
        }
        // Each version is made from the full part, aiming lower each time, which keeps errors from
        // adding up.
        const std::vector<std::uint32_t> full(
            data.indices.begin() + part.first_index,
            data.indices.begin() + part.first_index + part.index_count);
        std::size_t last_count = full.size();
        for (std::uint32_t level = 0; level < options.levels; ++level) {
            const auto target = static_cast<std::size_t>(static_cast<float>(last_count) *
                                                         options.reduction) /
                                3 * 3;
            const core::Result<mesh_simplifier::Simplified> simplified =
                simplifier.simplify(mesh_simplifier::Request{
                    .vertices = vertices,
                    .stride = sizeof(ModelVertex),
                    .indices = full,
                    .target_index_count = target,
                    .max_relative_error = 0.2f,
                    .keep_borders = true,
                });
            if (!simplified.has_value()) {
                return simplified.error();
            }
            const std::vector<std::uint32_t>& indices = simplified.value().indices;
            if (indices.empty() ||
                static_cast<float>(indices.size()) > static_cast<float>(last_count) * options.min_saving) {
                break;
            }
            part.lods.push_back(renderer::MeshLod{
                .first_index = static_cast<std::uint32_t>(data.indices.size()),
                .index_count = static_cast<std::uint32_t>(indices.size()),
                .error = simplified.value().error,
            });
            data.indices.insert(data.indices.end(), indices.begin(), indices.end());
            last_count = indices.size();
        }
    }
    return {};
}

std::vector<core::Mat4> rest_model_space(const ModelSkeleton& skeleton) {
    const std::size_t count = skeleton.parents.size();
    std::vector<core::Mat4> model_space(count);
    std::vector<bool> done(count, false);
    // Parents may come after their children, so each joint follows its chain up first.
    for (std::size_t joint = 0; joint < count; ++joint) {
        std::vector<std::size_t> chain;
        for (std::int32_t at = static_cast<std::int32_t>(joint);
             at >= 0 && static_cast<std::size_t>(at) < count && !done[static_cast<std::size_t>(at)] &&
             chain.size() <= count;
             at = skeleton.parents[static_cast<std::size_t>(at)]) {
            chain.push_back(static_cast<std::size_t>(at));
        }
        for (auto link = chain.rbegin(); link != chain.rend(); ++link) {
            const animation::JointTransform& rest = skeleton.rest_pose[*link];
            const core::Mat4 local = core::transform(rest.translation, rest.rotation, rest.scale);
            const std::int32_t parent = skeleton.parents[*link];
            model_space[*link] = parent >= 0 && static_cast<std::size_t>(parent) < count
                                     ? model_space[static_cast<std::size_t>(parent)] * local
                                     : local;
            done[*link] = true;
        }
    }
    return model_space;
}

void skinning_matrices(const ModelSkin& skin, std::span<const core::Mat4> model_space,
                       std::vector<core::Mat4>& out) {
    out.resize(skin.joints.size());
    for (std::size_t joint = 0; joint < skin.joints.size(); ++joint) {
        out[joint] = skin.joints[joint] < model_space.size()
                         ? model_space[skin.joints[joint]] * skin.inverse_bind[joint]
                         : core::Mat4{};
    }
}

core::Result<LodOptions> read_lod_options(const core::Config& config) {
    LodOptions options;
    const std::int64_t levels = config.get_int("lods.levels").value_or(options.levels);
    if (levels < 0 || levels > 8) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'lods.levels' must be from 0 to 8, not {}", levels)};
    }
    options.levels = static_cast<std::uint32_t>(levels);
    const double reduction = config.get_float("lods.reduction").value_or(options.reduction);
    if (!(reduction >= 0.1 && reduction <= 0.9)) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'lods.reduction' must be from 0.1 to 0.9, not {}",
                                       reduction)};
    }
    options.reduction = static_cast<float>(reduction);
    const std::int64_t min_triangles =
        config.get_int("lods.min_triangles").value_or(options.min_triangles);
    if (min_triangles < 1 || min_triangles > 1'000'000) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'lods.min_triangles' must be from 1 to 1000000, "
                                       "not {}",
                                       min_triangles)};
    }
    options.min_triangles = static_cast<std::uint32_t>(min_triangles);
    if (const std::optional<bool> cook = config.get_bool("lods.cook")) {
        options.cook = *cook;
    } else if (config.contains("lods.cook")) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'lods.cook' must be true or false"};
    }
    return options;
}

namespace {

// FNV-1a's steps, 64 bits, eight bytes at a time and then byte by byte: enough to tell a changed
// model from the one its cooked files were made from, as each step maps hashes one to one, so a
// file that differs in any word hashes differently from one of the same size. Eight times faster
// than byte by byte, which took a phone several milliseconds a model (ADR 0072).
std::uint64_t hash_bytes(std::span<const std::byte> bytes) {
    constexpr std::uint64_t k_prime = 1099511628211ull;
    std::uint64_t hash = 14695981039346656037ull;
    std::size_t at = 0;
    for (; at + sizeof(std::uint64_t) <= bytes.size(); at += sizeof(std::uint64_t)) {
        std::uint64_t word = 0;
        std::memcpy(&word, bytes.data() + at, sizeof(word));
        hash = (hash ^ word) * k_prime;
    }
    for (; at < bytes.size(); ++at) {
        hash = (hash ^ static_cast<std::uint64_t>(bytes[at])) * k_prime;
    }
    return hash;
}

class Writer {
public:
    template <typename Value> void put(Value value) {
        const auto* const bytes = reinterpret_cast<const std::byte*>(&value);
        m_bytes.insert(m_bytes.end(), bytes, bytes + sizeof(Value));
    }
    void put_all(std::span<const std::byte> bytes) {
        m_bytes.insert(m_bytes.end(), bytes.begin(), bytes.end());
    }
    std::vector<std::byte> take() {
        return std::move(m_bytes);
    }

private:
    std::vector<std::byte> m_bytes;
};

class Reader {
public:
    explicit Reader(std::span<const std::byte> bytes) : m_bytes(bytes) {}
    template <typename Value> bool get(Value& value) {
        if (m_at + sizeof(Value) > m_bytes.size()) {
            return false;
        }
        std::memcpy(&value, m_bytes.data() + m_at, sizeof(Value));
        m_at += sizeof(Value);
        return true;
    }
    bool get_all(std::span<std::byte> bytes) {
        if (bytes.size() > left()) {
            return false;
        }
        if (bytes.empty()) {
            return true;
        }
        std::memcpy(bytes.data(), m_bytes.data() + m_at, bytes.size());
        m_at += bytes.size();
        return true;
    }
    [[nodiscard]] std::size_t left() const {
        return m_bytes.size() - m_at;
    }

private:
    std::span<const std::byte> m_bytes;
    std::size_t m_at = 0;
};

constexpr std::uint32_t k_cooked_lods_magic = 0x444F4C44; // "DLOD"
constexpr std::uint32_t k_cooked_clips_magic = 0x504C4344; // "DCLP"
// No clip, name or format is anywhere near this long; a longer one means a damaged file.
constexpr std::uint64_t k_most_cooked_bytes = 256ull * 1024 * 1024;

core::Error stale(std::string_view why) {
    return core::Error{core::ErrorCode::InvalidArgument,
                       std::format("The cooked levels of detail don't match: {}", why)};
}

} // namespace

std::string cooked_lods_path(std::string_view model_path) {
    const std::size_t slash = model_path.rfind('/');
    const std::size_t dot = model_path.rfind('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return std::string(model_path) + ".lods";
    }
    return std::string(model_path.substr(0, dot)) + ".lods";
}

core::Result<ClipOptions> read_clip_options(const core::Config& config) {
    ClipOptions options;
    if (const std::optional<bool> cook = config.get_bool("clips.cook")) {
        options.cook = *cook;
    } else if (config.contains("clips.cook")) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'clips.cook' must be true or false"};
    }
    const double tolerance = config.get_float("clips.tolerance").value_or(options.tolerance);
    if (!(tolerance >= 0.0 && tolerance <= 0.1)) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'clips.tolerance' must be from 0 to 0.1, not {}",
                                       tolerance)};
    }
    options.tolerance = static_cast<float>(tolerance);
    return options;
}

std::string cooked_clips_path(std::string_view model_path) {
    const std::size_t slash = model_path.rfind('/');
    const std::size_t dot = model_path.rfind('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return std::string(model_path) + ".clips";
    }
    return std::string(model_path.substr(0, dot)) + ".clips";
}

std::string clip_events_path(std::string_view model_path) {
    const std::size_t slash = model_path.rfind('/');
    const std::size_t dot = model_path.rfind('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return std::string(model_path) + ".events.toml";
    }
    return std::string(model_path.substr(0, dot)) + ".events.toml";
}

core::Result<void> read_clip_events(ModelData& model, std::string_view text) {
    const core::Result<core::Config> parsed = core::Config::parse(text);
    if (!parsed.has_value()) {
        return parsed.error();
    }
    const core::Config& config = parsed.value();
    const auto invalid = [](std::string message) {
        return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
    };

    // Everything is checked before any clip changes.
    std::vector<std::vector<ClipEvent>> events(model.clips.size());
    for (const std::string_view clip_name : config.tables_in("")) {
        const auto clip = std::ranges::find(model.clips, clip_name, &ModelClip::name);
        if (clip == model.clips.end()) {
            return invalid(std::format("There is no clip '{}'", clip_name));
        }
        if (!config.tables_in(clip_name).empty()) {
            return invalid(std::format("Clip '{}' holds a table; it holds only lists of times",
                                       clip_name));
        }
        const auto index = static_cast<std::size_t>(clip - model.clips.begin());
        for (const std::string_view event_name : config.keys_in(clip_name)) {
            const std::string key = std::format("{}.{}", clip_name, event_name);
            const auto times = config.get_float_list(key);
            if (!times.has_value()) {
                return invalid(std::format("Event '{}' in clip '{}' isn't a list of times",
                                           event_name, clip_name));
            }
            for (const double time : *times) {
                if (!(time >= 0.0 && time <= static_cast<double>(clip->duration))) {
                    return invalid(std::format(
                        "Event '{}' in clip '{}' is at {} s, outside the clip's {} s", event_name,
                        clip_name, time, clip->duration));
                }
                events[index].push_back(
                    ClipEvent{.time = static_cast<float>(time), .name = std::string(event_name)});
            }
        }
    }
    for (std::size_t index = 0; index < model.clips.size(); ++index) {
        std::ranges::stable_sort(events[index], {}, &ClipEvent::time);
        model.clips[index].events = std::move(events[index]);
    }
    return {};
}

std::vector<std::byte> write_cooked_lods(const ModelData& data, std::span<const std::byte> source,
                                         const LodOptions& options) {
    Writer out;
    out.put(k_cooked_lods_magic);
    out.put(k_cooked_lods_version);
    out.put(options.levels);
    out.put(options.reduction);
    out.put(options.min_triangles);
    out.put(options.min_saving);
    out.put(static_cast<std::uint64_t>(source.size()));
    out.put(hash_bytes(source));
    out.put(static_cast<std::uint32_t>(data.vertices.size()));
    // The indices before the first version, which every version follows.
    std::size_t base = data.indices.size();
    for (const ModelPart& part : data.parts) {
        for (const renderer::MeshLod& lod : part.lods) {
            base = std::min<std::size_t>(base, lod.first_index);
        }
    }
    out.put(static_cast<std::uint32_t>(base));
    out.put(static_cast<std::uint32_t>(data.parts.size()));
    for (const ModelPart& part : data.parts) {
        out.put(part.first_index);
        out.put(part.index_count);
        out.put(static_cast<std::uint32_t>(part.lods.size()));
        for (const renderer::MeshLod& lod : part.lods) {
            out.put(lod.index_count);
            out.put(lod.error);
        }
    }
    for (const ModelPart& part : data.parts) {
        for (const renderer::MeshLod& lod : part.lods) {
            for (std::uint32_t index = 0; index < lod.index_count; ++index) {
                out.put(data.indices[std::size_t{lod.first_index} + index]);
            }
        }
    }
    return out.take();
}

std::vector<std::byte> write_cooked_clips(const ModelData& data, std::span<const std::byte> source,
                                          std::string_view format) {
    Writer out;
    const auto put_bytes = [&out](std::span<const std::byte> bytes) {
        out.put(static_cast<std::uint64_t>(bytes.size()));
        out.put_all(bytes);
    };
    const auto put_text = [&put_bytes](std::string_view text) {
        put_bytes(std::as_bytes(std::span(text.data(), text.size())));
    };
    out.put(k_cooked_clips_magic);
    out.put(k_cooked_clips_version);
    out.put(static_cast<std::uint64_t>(source.size()));
    out.put(hash_bytes(source));
    put_text(format);
    out.put(static_cast<std::uint32_t>(data.clips.size()));
    for (const ModelClip& clip : data.clips) {
        put_text(clip.name);
        put_bytes(clip.cooked);
    }
    return out.take();
}

core::Result<void> apply_cooked_clips(ModelData& data, std::span<const std::byte> cooked,
                                      std::span<const std::byte> source) {
    const auto stale_clips = [](std::string_view why) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("The cooked clips don't match: {}", why)};
    };
    Reader in(cooked);
    const auto get_bytes = [&in](std::vector<std::byte>& bytes) {
        std::uint64_t size = 0;
        if (!in.get(size) || size > in.left() || size > k_most_cooked_bytes) {
            return false;
        }
        bytes.resize(static_cast<std::size_t>(size));
        return in.get_all(bytes);
    };
    const auto get_text = [&get_bytes](std::string& text) {
        std::vector<std::byte> bytes;
        if (!get_bytes(bytes)) {
            return false;
        }
        text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return true;
    };
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    if (!in.get(magic) || magic != k_cooked_clips_magic) {
        return stale_clips("not a cooked clips file");
    }
    if (!in.get(version) || version != k_cooked_clips_version) {
        return stale_clips("made by another version of the cook tool");
    }
    std::uint64_t source_size = 0;
    std::uint64_t source_hash = 0;
    std::string format;
    std::uint32_t clips = 0;
    if (!in.get(source_size) || !in.get(source_hash) || !get_text(format) || !in.get(clips)) {
        return stale_clips("the file is cut short");
    }
    if (source_size != source.size() || source_hash != hash_bytes(source)) {
        return stale_clips("the model changed");
    }
    if (clips != data.clips.size()) {
        return stale_clips("the model is read differently");
    }
    std::vector<std::vector<std::byte>> bytes(clips);
    for (std::uint32_t index = 0; index < clips; ++index) {
        std::string name;
        if (!get_text(name) || !get_bytes(bytes[index])) {
            return stale_clips("the file is cut short");
        }
        if (name != data.clips[index].name) {
            return stale_clips("the model is read differently");
        }
    }
    if (in.left() != 0) {
        return stale_clips("the file has the wrong size");
    }
    for (std::uint32_t index = 0; index < clips; ++index) {
        data.clips[index].cooked = std::move(bytes[index]);
    }
    data.cooked_clip_format = std::move(format);
    return {};
}

core::Result<void> apply_cooked_lods(ModelData& data, std::span<const std::byte> cooked,
                                     std::span<const std::byte> source,
                                     const LodOptions& options) {
    Reader in(cooked);
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    if (!in.get(magic) || magic != k_cooked_lods_magic) {
        return stale("not a cooked levels-of-detail file");
    }
    if (!in.get(version) || version != k_cooked_lods_version) {
        return stale("made by another version of the cook tool");
    }
    LodOptions made_with;
    std::uint64_t source_size = 0;
    std::uint64_t source_hash = 0;
    std::uint32_t vertices = 0;
    std::uint32_t base = 0;
    std::uint32_t parts = 0;
    if (!in.get(made_with.levels) || !in.get(made_with.reduction) ||
        !in.get(made_with.min_triangles) || !in.get(made_with.min_saving) ||
        !in.get(source_size) || !in.get(source_hash) || !in.get(vertices) || !in.get(base) ||
        !in.get(parts)) {
        return stale("the file is cut short");
    }
    if (made_with.levels != options.levels || made_with.reduction != options.reduction ||
        made_with.min_triangles != options.min_triangles ||
        made_with.min_saving != options.min_saving) {
        return stale("the [lods] settings changed");
    }
    if (source_size != source.size() || source_hash != hash_bytes(source)) {
        return stale("the model changed");
    }
    if (vertices != data.vertices.size() || base != data.indices.size() ||
        parts != data.parts.size()) {
        return stale("the model is read differently");
    }
    struct Version {
        std::uint32_t index_count = 0;
        float error = 0.0f;
    };
    std::vector<std::vector<Version>> versions(parts);
    std::size_t total = 0;
    for (std::uint32_t index = 0; index < parts; ++index) {
        std::uint32_t first = 0;
        std::uint32_t count = 0;
        std::uint32_t lods = 0;
        if (!in.get(first) || !in.get(count) || !in.get(lods) || lods > 64) {
            return stale("the file is cut short");
        }
        if (first != data.parts[index].first_index || count != data.parts[index].index_count) {
            return stale("the model is read differently");
        }
        versions[index].resize(lods);
        for (Version& version_of : versions[index]) {
            if (!in.get(version_of.index_count) || !in.get(version_of.error)) {
                return stale("the file is cut short");
            }
            total += version_of.index_count;
        }
    }
    if (in.left() != total * sizeof(std::uint32_t)) {
        return stale("the file has the wrong size");
    }
    std::vector<std::uint32_t> indices(total);
    for (std::uint32_t& index : indices) {
        if (!in.get(index) || index >= vertices) {
            return stale("an index is out of range");
        }
    }
    // Appended as generate_lods appends them, part after part.
    std::size_t next = 0;
    for (std::uint32_t index = 0; index < parts; ++index) {
        ModelPart& part = data.parts[index];
        part.lods.clear();
        for (const Version& version_of : versions[index]) {
            part.lods.push_back(renderer::MeshLod{
                .first_index = static_cast<std::uint32_t>(data.indices.size()),
                .index_count = version_of.index_count,
                .error = version_of.error,
            });
            data.indices.insert(data.indices.end(), indices.begin() + static_cast<std::ptrdiff_t>(next),
                                indices.begin() + static_cast<std::ptrdiff_t>(next + version_of.index_count));
            next += version_of.index_count;
        }
    }
    return {};
}

} // namespace dream::runtime
