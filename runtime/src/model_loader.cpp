#include "dream/runtime/model.h"

#include "dream/core/log.h"
#include "dream/runtime/texture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

// The same format, read as sRGB colors or as linear data.
rhi::TextureFormat with_color_space(rhi::TextureFormat format, bool srgb) {
    using enum rhi::TextureFormat;
    switch (format) {
    case Rgba8Srgb:
    case Rgba8Unorm:
        return srgb ? Rgba8Srgb : Rgba8Unorm;
    case Bc7Srgb:
    case Bc7Unorm:
        return srgb ? Bc7Srgb : Bc7Unorm;
    case Astc4x4Srgb:
    case Astc4x4Unorm:
        return srgb ? Astc4x4Srgb : Astc4x4Unorm;
    default:
        return format;
    }
}

// How to stream an image, or nothing for one that is better whole.
std::optional<StreamedImage> streamed_image(texture_decoder::TextureDecoder& decoder,
                                            const rhi::Device& device, const ImageData& image,
                                            std::uint32_t stream_from) {
    if (image.file.empty()) {
        return std::nullopt;
    }
    core::Result<texture_decoder::Levels> levels = decoder.levels(image.ktx2, device);
    if (!levels.has_value()) {
        return std::nullopt;
    }
    const rhi::TextureDesc& whole = levels.value().desc;
    const std::uint32_t kept = kept_level_of(whole, stream_from);
    if (kept == 0 || levels.value().file_bytes.size() != whole.mip_levels) {
        return std::nullopt;
    }
    return StreamedImage{.whole = whole,
                         .kept_level = kept,
                         .file_bytes = std::move(levels.value().file_bytes),
                         .path = image.file,
                         .offset = image.offset};
}

float uv_per_meter(const ModelData& data, const ModelPart& part) {
    double surface = 0.0;
    double shown = 0.0;
    const std::size_t end = std::min<std::size_t>(std::size_t{part.first_index} + part.index_count,
                                                  data.indices.size());
    for (std::size_t index = part.first_index; index + 2 < end; index += 3) {
        const std::array<std::uint32_t, 3> corners{data.indices[index], data.indices[index + 1],
                                                   data.indices[index + 2]};
        if (std::ranges::any_of(
                corners, [&](std::uint32_t corner) { return corner >= data.vertices.size(); })) {
            continue;
        }
        const ModelVertex& a = data.vertices[corners[0]];
        const ModelVertex& b = data.vertices[corners[1]];
        const ModelVertex& c = data.vertices[corners[2]];
        surface += core::length(core::cross(b.position - a.position, c.position - a.position));
        const core::Vec2 ab = b.uv - a.uv;
        const core::Vec2 ac = c.uv - a.uv;
        shown += std::abs(static_cast<double>(ab.x) * ac.y - static_cast<double>(ab.y) * ac.x);
    }
    return surface > 0.0 ? static_cast<float>(std::sqrt(shown / surface)) : 0.0f;
}

// What the shape keys need, of the model's vertices only those of the parts they move.
ModelShapes shapes_of(const ModelData& data) {
    ModelShapes shapes;
    if (std::ranges::none_of(data.parts, &ModelPart::reshapes)) {
        return shapes;
    }
    constexpr std::uint32_t k_none = ~0U;
    std::vector<std::uint32_t> numbers(data.vertices.size(), k_none);
    const auto add = [&](std::uint32_t first, std::uint32_t count) {
        const auto start = static_cast<std::uint32_t>(shapes.indices.size());
        const std::size_t end =
            std::min<std::size_t>(std::size_t{first} + count, data.indices.size());
        for (std::size_t index = first; index < end; ++index) {
            const std::uint32_t vertex = data.indices[index];
            if (vertex >= numbers.size()) {
                shapes.indices.push_back(0);
                continue;
            }
            if (numbers[vertex] == k_none) {
                numbers[vertex] = static_cast<std::uint32_t>(shapes.vertices.size());
                shapes.vertices.push_back(data.vertices[vertex]);
            }
            shapes.indices.push_back(numbers[vertex]);
        }
        return start;
    };
    shapes.parts.resize(data.parts.size());
    for (std::size_t index = 0; index < data.parts.size(); ++index) {
        const ModelPart& part = data.parts[index];
        if (!part.reshapes) {
            continue;
        }
        shapes.parts[index].first_index = add(part.first_index, part.index_count);
        for (renderer::MeshLod lod : part.lods) {
            lod.first_index = add(lod.first_index, lod.index_count);
            shapes.parts[index].lods.push_back(lod);
        }
    }
    if (const std::size_t bytes = shapes.vertices.size() * sizeof(ModelVertex);
        bytes > rhi::k_max_frame_vertex_bytes) {
        DREAM_LOG_ERROR(
            "A model's shape keys move parts of {} vertices together, and {} is the most "
            "that a frame can change, so it stays at rest",
            shapes.vertices.size(), rhi::k_max_frame_vertex_bytes / sizeof(ModelVertex));
        return {};
    }
    shapes.keys = data.shape_keys;
    for (ModelShapeKey& key : shapes.keys) {
        std::erase_if(key.moves, [&](shape_keys::Move& move) {
            move.vertex = move.vertex < numbers.size() ? numbers[move.vertex] : k_none;
            return move.vertex == k_none;
        });
    }
    return shapes;
}

} // namespace

core::Result<PreparedModel> prepare_model(const rhi::Device& device, const ModelData& data,
                                          texture_decoder::TextureDecoder* decoder,
                                          std::uint32_t stream_from) {
    PreparedModel prepared;
    prepared.images.resize(data.images.size());
    for (std::size_t index = 0; index < data.images.size(); ++index) {
        const ImageData& image = data.images[index];
        if (image.ktx2.empty()) {
            continue;
        }
        std::optional<StreamedImage> streamed =
            stream_from > 0 && decoder != nullptr
                ? streamed_image(*decoder, device, image, stream_from)
                : std::nullopt;
        core::Result<TextureData> loaded =
            streamed.has_value() ? decoder->decode_from(image.ktx2, device, streamed->kept_level)
                                 : decode_cooked_texture(decoder, image.ktx2, device, image.name);
        if (!loaded.has_value()) {
            return loaded.error();
        }
        // How the material uses it decides how it is read. The bytes are the same either way, but
        // the cooking made its smaller levels for the color space its name asked for.
        rhi::TextureDesc& desc = loaded.value().desc;
        if (rhi::is_srgb(desc.format) != image.color) {
            DREAM_LOG_WARNING("'{}' was cooked as {}, but a material reads it as {}; see "
                              "docs/guides/materials.md on naming textures",
                              image.name, image.color ? "linear data" : "colors",
                              image.color ? "colors" : "linear data");
            desc.format = with_color_space(desc.format, image.color);
        }
        if (streamed.has_value()) {
            streamed->whole.format = desc.format;
            prepared.streamed.resize(data.images.size());
            prepared.streamed[index] = std::move(streamed);
        }
        prepared.images[index] = std::move(loaded).value();
    }

    // Each part's bounds, for the renderer to skip parts out of view. A skinned part also gets a
    // box per joint that moves its vertices, which the posed part's box is made from.
    prepared.parts = data.parts;
    prepared.shapes = shapes_of(data);
    // How far shape keys take each vertex that they move, for the boxes to hold every shape.
    std::map<std::uint32_t, core::Aabb> reached;
    for (const ModelShapeKey& key : data.shape_keys) {
        for (const shape_keys::Move& move : key.moves) {
            if (move.vertex < data.vertices.size()) {
                reached[move.vertex].add(data.vertices[move.vertex].position + move.position);
            }
        }
    }
    for (ModelPart& part : prepared.parts) {
        part.bounds = {};
        part.joint_bounds.clear();
        const bool skinned =
            part.skin >= 0 && static_cast<std::size_t>(part.skin) < data.skins.size();
        part.uv_per_meter = uv_per_meter(data, part);
        std::map<std::uint32_t, core::Aabb> by_joint;
        const std::size_t end = std::min<std::size_t>(
            std::size_t{part.first_index} + part.index_count, data.indices.size());
        for (std::size_t index = part.first_index; index < end; ++index) {
            const std::uint32_t vertex = data.indices[index];
            if (vertex >= data.vertices.size()) {
                continue;
            }
            const ModelVertex& v = data.vertices[vertex];
            const auto add = [&](const core::Vec3& position) {
                part.bounds.add(position);
                if (skinned) {
                    for (std::size_t slot = 0; slot < 4; ++slot) {
                        if (v.weights[slot] > 0) {
                            by_joint[v.joints[slot]].add(position);
                        }
                    }
                }
            };
            add(v.position);
            if (const auto found = part.reshapes ? reached.find(vertex) : reached.end();
                found != reached.end()) {
                add(found->second.min);
                add(found->second.max);
            }
        }
        for (const auto& [joint, bounds] : by_joint) {
            part.joint_bounds.push_back(JointBounds{.joint = joint, .bounds = bounds});
        }
    }
    return prepared;
}

core::Result<std::optional<ModelAsset>> ModelUpload::step(const ModelData& data,
                                                          PreparedModel& prepared) {
    const auto unfinished = [] { return std::optional<ModelAsset>{}; };
    if (!m_vertices.has_value()) {
        const auto vertices = m_device.create_buffer(rhi::BufferUsage::Vertex,
                                                     std::as_bytes(std::span(data.vertices)));
        if (!vertices.has_value()) {
            return vertices.error();
        }
        m_vertices.emplace(m_device, vertices.value());
        return unfinished();
    }
    if (!m_indices.has_value()) {
        const auto indices =
            m_device.create_buffer(rhi::BufferUsage::Index, std::as_bytes(std::span(data.indices)));
        if (!indices.has_value()) {
            return indices.error();
        }
        m_indices.emplace(m_device, indices.value());
        return unfinished();
    }
    if (!m_clusters.has_value() && !data.clusters.data.empty()) {
        const auto clusters = m_device.create_buffer(rhi::BufferUsage::Storage,
                                                     std::as_bytes(std::span(data.clusters.data)));
        if (!clusters.has_value()) {
            return clusters.error();
        }
        m_clusters.emplace(m_device, clusters.value());
        return unfinished();
    }
    if (!m_shape_indices.has_value() && !prepared.shapes.indices.empty()) {
        const auto indices = m_device.create_buffer(
            rhi::BufferUsage::Index, std::as_bytes(std::span(prepared.shapes.indices)));
        if (!indices.has_value()) {
            return indices.error();
        }
        m_shape_indices.emplace(m_device, indices.value());
        prepared.shapes.indices = {};
        return unfinished();
    }
    if (const std::size_t index = m_textures.size(); index < data.images.size()) {
        const ImageData& image = data.images[index];
        core::Result<rhi::TextureHandle> texture = rhi::TextureHandle{};
        if (!image.ktx2.empty()) {
            TextureData& cooked = prepared.images[index];
            texture = m_device.create_texture(cooked.desc, cooked.pixels);
            cooked.pixels = {};
        } else {
            texture = m_device.create_texture(
                rhi::TextureDesc{.width = image.width,
                                 .height = image.height,
                                 .format = image.color ? rhi::TextureFormat::Rgba8Srgb
                                                       : rhi::TextureFormat::Rgba8Unorm},
                image.pixels);
        }
        if (!texture.has_value()) {
            return texture.error();
        }
        m_textures.emplace_back(m_device, texture.value());
        return unfinished();
    }

    const auto texture_of = [&](int image) {
        return image >= 0 && static_cast<std::size_t>(image) < m_textures.size()
                   ? m_textures[static_cast<std::size_t>(image)].get()
                   : rhi::TextureHandle{};
    };
    std::vector<ModelMaterial> materials;
    materials.reserve(data.materials.size());
    for (const ModelMaterialData& material : data.materials) {
        materials.push_back(ModelMaterial{
            .base_color = material.base_color,
            .metallic = material.metallic,
            .roughness = material.roughness,
            .normal_scale = material.normal_scale,
            .occlusion_strength = material.occlusion_strength,
            .emissive = material.emissive,
            .alpha_mode = material.alpha_mode,
            .alpha_cutoff = material.alpha_cutoff,
            .double_sided = material.double_sided,
            .base_color_texture = texture_of(material.image),
            .normal_texture = texture_of(material.normal_image),
            .metallic_roughness_texture = texture_of(material.metallic_roughness_image),
            .occlusion_texture = texture_of(material.occlusion_image),
            .emissive_texture = texture_of(material.emissive_image),
        });
    }

    ModelAsset asset{std::move(*m_vertices), std::move(*m_indices), std::move(m_textures),
                     std::move(materials), std::move(prepared.parts)};
    if (m_clusters.has_value()) {
        asset.clusters.emplace(std::move(*m_clusters));
    }
    if (m_shape_indices.has_value()) {
        asset.shape_indices.emplace(std::move(*m_shape_indices));
    }
    asset.shapes = std::move(prepared.shapes);
    asset.vertex_count = static_cast<std::uint32_t>(data.vertices.size());
    asset.cluster_vertices_at = data.clusters.vertices_at;
    asset.cluster_triangles_at = data.clusters.triangles_at;
    asset.skeleton = data.skeleton;
    asset.skins = data.skins;
    asset.clips = data.clips;
    asset.cooked_clip_format = data.cooked_clip_format;
    const std::vector<core::Mat4> rest = rest_model_space(data.skeleton);
    for (const ModelSkin& skin : data.skins) {
        skinning_matrices(skin, rest, asset.rest_skinning.emplace_back());
    }
    return std::optional<ModelAsset>(std::move(asset));
}

core::Result<ModelAsset> create_model_asset(rhi::Device& device, const ModelData& data,
                                            texture_decoder::TextureDecoder* decoder) {
    core::Result<PreparedModel> prepared = prepare_model(device, data, decoder);
    if (!prepared.has_value()) {
        return prepared.error();
    }
    ModelUpload upload(device);
    while (true) {
        core::Result<std::optional<ModelAsset>> asset = upload.step(data, prepared.value());
        if (!asset.has_value()) {
            return asset.error();
        }
        if (asset.value().has_value()) {
            return std::move(*asset.value());
        }
    }
}

} // namespace dream::runtime
