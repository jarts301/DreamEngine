#pragma once

#include "dream/animation/animation.h"
#include "dream/core/config.h"
#include "dream/core/math/bounds.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/mesh_clusterer/mesh_clusterer.h"
#include "dream/mesh_simplifier/mesh_simplifier.h"
#include "dream/renderer/scene_renderer.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/material_shader.h"
#include "dream/runtime/streamed_textures.h"
#include "dream/runtime/texture.h"
#include "dream/shape_keys/shape_keys.h"
#include "dream/tangent_generator/tangent_generator.h"
#include "dream/texture_decoder/texture_decoder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

// A graphics resource that is released when this object goes away.
template <typename Handle, void (rhi::Device::*Destroy)(Handle)> class GpuResource {
public:
    GpuResource(rhi::Device& device, Handle handle) : m_device(&device), m_handle(handle) {}

    GpuResource(GpuResource&& other) noexcept
        : m_device(other.m_device), m_handle(std::exchange(other.m_handle, Handle{})) {}

    GpuResource& operator=(GpuResource&&) = delete;

    ~GpuResource() {
        if (m_handle.is_valid()) {
            (m_device->*Destroy)(m_handle);
        }
    }

    [[nodiscard]] Handle get() const noexcept {
        return m_handle;
    }

private:
    rhi::Device* m_device;
    Handle m_handle;
};

using GpuBuffer = GpuResource<rhi::BufferHandle, &rhi::Device::destroy_buffer>;
using GpuTexture = GpuResource<rhi::TextureHandle, &rhi::Device::destroy_texture>;
using GpuShader = GpuResource<rhi::ShaderHandle, &rhi::Device::destroy_shader>;
using GpuPipeline = GpuResource<rhi::PipelineHandle, &rhi::Device::destroy_pipeline>;

// The vertices of every model, as the renderer module draws them.
using ModelVertex = renderer::MeshVertex;

// Four bytes per pixel, row by row from the top. A cooked image instead keeps its KTX2 file in
// `ktx2`, transcoded for the device when the model goes to the GPU, and the rest is left empty.
struct ImageData {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::byte> pixels{};
    std::vector<std::byte> ktx2{};
    // Whether it holds sRGB colors, like a base color; otherwise linear data, like a normal map.
    // An image used both ways is kept twice.
    bool color = true;
    // Its file name, or its place in the model, for messages.
    std::string name{};
    // Where its bytes are, to read some of them again (ADR 0195): its own file, as the model names
    // it, or empty for one inside the model's, and from where on.
    std::string file{};
    std::uint64_t offset = 0;
};

// A material, in glTF's metallic-roughness model (ADR 0033). The textures are indices into
// ModelData::images, or -1 for none.
struct ModelMaterialData {
    core::Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    float normal_scale = 1.0f;
    float occlusion_strength = 1.0f;
    core::Vec3 emissive{0.0f, 0.0f, 0.0f};
    renderer::AlphaMode alpha_mode = renderer::AlphaMode::Opaque;
    float alpha_cutoff = 0.5f;
    bool double_sided = false;

    int image = -1;
    int normal_image = -1;
    int metallic_roughness_image = -1;
    int occlusion_image = -1;
    int emissive_image = -1;

    // Its name in the file, as Blender's materials have, for the material files to call it by.
    std::string name{};
    // What a material file gives it (ADR 0143): the game's shader for it, or none; how far, in the
    // model's units, that moves a vertex at most; and the shader's parameters.
    std::string shader{};
    float shader_moves = 0.0f;
    MaterialParameters shader_parameters{};
};

// A box around the vertices one joint of a skin moves, in the skin's bind space.
struct JointBounds {
    std::uint32_t joint = 0;
    core::Aabb bounds;
};

struct ModelPart {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    std::uint32_t material = 0;
    // Around the part's vertices, in model space. create_model_asset works it out.
    core::Aabb bounds;
    // Simpler versions of the part, each simpler than the last, from generate_lods.
    std::vector<renderer::MeshLod> lods;
    // The skin that moves the part, an index into ModelData::skins, or -1 for a static part.
    std::int32_t skin = -1;
    // For a skinned part, a box per joint that moves any of its vertices, from which the posed
    // part's box is worked out each frame. create_model_asset works it out.
    std::vector<JointBounds> joint_bounds{};
    // Whether shape keys move any of its vertices (ADR 0198).
    bool reshapes = false;
    // Which of the model's clusters are the part's, from make_clusters, and how many. 0 for none.
    std::uint32_t first_cluster = 0;
    std::uint32_t cluster_count = 0;
    // How much of its textures' width a meter of the part's surface shows, in the model's units, on
    // average. prepare_model works it out. 0 where texture coordinates stay in one place, or there
    // are none.
    float uv_per_meter = 0.0f;
};

// A model's parts in clusters, as renderer::MeshClusters lays them out (ADR 0194).
struct ModelClusters {
    std::vector<std::array<std::uint32_t, 4>> data;
    std::uint32_t vertices_at = 0;
    std::uint32_t triangles_at = 0;
};

// The joints a model's skins hang from (ADR 0036): every glTF node a skin uses as a joint, and
// every node above those, so an armature's own transform poses the model as glTF says. Empty for a
// model without skins.
struct ModelSkeleton {
    std::vector<std::int32_t> parents;
    std::vector<animation::JointTransform> rest_pose;
    std::vector<std::string> names;
};

// The joints one skinned mesh is bound to.
struct ModelSkin {
    // Each skin joint's index in the skeleton. The vertices' joint indices index this list.
    std::vector<std::uint32_t> joints;
    // From the mesh's space to each joint's, as the mesh was bound.
    std::vector<core::Mat4> inverse_bind;
};

// A named moment in a clip, such as a footstep (ADR 0069).
struct ClipEvent {
    float time = 0.0f; // seconds from the clip's start
    std::string name;
};

// A shape that parts of a model can take, such as a smile (ADR 0198). Blender calls them shape keys
// and glTF morph targets. Those of several meshes with one name are one.
struct ModelShapeKey {
    std::string name;
    // How much of it shows when nothing says otherwise, from 0 to 1.
    float weight = 0.0f;
    std::vector<shape_keys::Move> moves;
};

// How much of a shape key a clip shows as it plays.
struct ShapeKeyTrack {
    std::uint32_t key = 0;
    std::vector<animation::Key<float>> keys;
};

// One of a model's animations, as keyframes per skeleton joint.
struct ModelClip {
    std::string name;
    float duration = 0.0f;
    std::vector<animation::JointTrack> tracks;
    // Only of the keys that it moves.
    std::vector<ShapeKeyTrack> shape_tracks{};
    std::vector<ClipEvent> events; // in order of time, from the model's events file
    // The clip as the build cooked it (ADR 0072), in the model's cooked_clip_format; empty if not.
    std::vector<std::byte> cooked;
};

// A model in ordinary memory, before anything is sent to the GPU.
struct ModelData {
    std::vector<ModelVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<ModelPart> parts;
    std::vector<ModelMaterialData> materials;
    std::vector<ImageData> images;
    ModelSkeleton skeleton{};
    std::vector<ModelSkin> skins{};
    std::vector<ModelClip> clips{};
    // Their moves name `vertices`.
    std::vector<ModelShapeKey> shape_keys{};
    // The animation module's form of the clips' cooked bytes, if they have any (ADR 0072).
    std::string cooked_clip_format{};
    // From make_clusters. Without data where no part is detailed enough.
    ModelClusters clusters{};
};

// Each skeleton joint's transform in the model's space, posed at rest.
[[nodiscard]] std::vector<core::Mat4> rest_model_space(const ModelSkeleton& skeleton);

// A skin's skinning matrices for a posed skeleton, whose joints' model-space transforms are
// `model_space`, written into `out`, one per skin joint.
void skinning_matrices(const ModelSkin& skin, std::span<const core::Mat4> model_space,
                       std::vector<core::Mat4>& out);

// How generate_lods makes the simpler versions of a model.
struct LodOptions {
    // How many simpler versions each part gets, at most.
    std::uint32_t levels = 3;
    // Each version aims for this fraction of the last one's triangles.
    float reduction = 0.5f;
    // Parts with fewer triangles than this get none.
    std::uint32_t min_triangles = 64;
    // A version that keeps more than this fraction of the last one's triangles isn't worth having,
    // and ends the list.
    float min_saving = 0.8f;
    // Whether the build makes them, with the model cook tool, instead of the runtime as models
    // load (ADR 0042). Only the build reads it.
    bool cook = true;
};

// Reads the [lods] table of a project's configuration:
//
//     [lods]
//     levels = 3          # Versions per part, at most; 0 makes none.
//     reduction = 0.5     # Each aims for this fraction of the last one's triangles.
//     min_triangles = 64  # Smaller parts get none.
//     cook = true         # Made at build time, where the build can.
[[nodiscard]] core::Result<LodOptions> read_lod_options(const core::Config& config);

// Levels of detail made at build time (ADR 0042): a model's simpler versions, cooked by the model
// cook tool into a file beside it, which the runtime reads in place of making them as the model
// loads. The file names the model it was made from, by its size and a hash of its bytes, and the
// options and geometry it was made with, so a model or setting changed since is noticed, and its
// versions are made again as it loads.
// Version 2 hashes the model eight bytes at a time (ADR 0072).
inline constexpr std::uint32_t k_cooked_lods_version = 2;

// Where a model's cooked versions are: "models/ball.glb" has "models/ball.lods".
[[nodiscard]] std::string cooked_lods_path(std::string_view model_path);

// Clips built at build time (ADR 0072): each of a model's clips built by the animation module the
// game lists first, with keys that change little left out, cooked by the model cook tool into a
// file beside the model. The runtime reads them in place of building the clips as the model loads.
// The file names the model it was made from, by its size and a hash of its bytes, and the module's
// form, so a model changed since, or another module, is noticed, and the clips are built as the
// model loads.
inline constexpr std::uint32_t k_cooked_clips_version = 1;

// How the model cook tool cooks clips, from the [clips] table of a project's configuration:
//
//     [clips]
//     cook = true        # false builds clips as models load
//     tolerance = 0.0    # how far, in metres, leaving keys out may move a joint, from 0, which
//                        # keeps every key, to 0.1
struct ClipOptions {
    bool cook = true;
    float tolerance = 0.0f;
};
[[nodiscard]] core::Result<ClipOptions> read_clip_options(const core::Config& config);

// Where a model's cooked clips are: "models/walker.glb" has "models/walker.clips".
[[nodiscard]] std::string cooked_clips_path(std::string_view model_path);

// The cooked clips of `data`, each clip's `cooked` bytes made by the animation module whose form
// is `format`, from the model file `source`.
[[nodiscard]] std::vector<std::byte> write_cooked_clips(const ModelData& data,
                                                       std::span<const std::byte> source,
                                                       std::string_view format);

// Gives `data`'s clips, parsed from `source`, the bytes cooked for them, and `data` their form.
// Fails, leaving `data` as it was, if they were made from another file or are clips the model
// doesn't have.
[[nodiscard]] core::Result<void> apply_cooked_clips(ModelData& data,
                                                    std::span<const std::byte> cooked,
                                                    std::span<const std::byte> source);

// Where a model's animation events are (ADR 0069): "models/walker.glb" has
// "models/walker.events.toml".
[[nodiscard]] std::string clip_events_path(std::string_view model_path);

// Reads a model's events file into its clips' events (ADR 0069). The file has a table for each
// clip, named as the clip is, holding for each event its name and a list of the times, in
// seconds, it falls at:
//
//     [walk]
//     footstep_left = [0.0]
//     footstep_right = [0.5]
//
// A clip the model doesn't have, or a time outside its clip, is an error, and on an error the
// clips are left as they were.
[[nodiscard]] core::Result<void> read_clip_events(ModelData& model, std::string_view text);

// Where a model's material file is (ADR 0143): "models/tree.glb" has "models/tree.materials.toml".
[[nodiscard]] std::string materials_path(std::string_view model_path);
// The material file of every model in a folder: "models/materials.toml" for "models/tree.glb".
[[nodiscard]] std::string folder_materials_path(std::string_view model_path);

// Gives a model's materials the shaders that its own material file and its folder's name (ADR
// 0143). Each has a table for each material, named as in Blender:
//
//     [leaves]
//     shader = "leaves"      # The game's shaders/leaves.slang.
//     moves = 0.3            # How far the shader moves a vertex, at most, in meters.
//     alpha_mode = "mask"    # In place of the model's: "opaque", "mask" or "blend".
//     double_sided = true    # In place of the model's.
//     strength = 0.2         # The shader's own parameters, each a number or a list of up to four.
//
// `[leaves]` is also for materials called "leaves.001" and so on, as Blender names copies, unless
// they have a table of their own. The model's file goes before the folder's, table by table. Either
// text may be empty. On an error, which says which file it is in, the materials are left as they
// were. Returns the names of the model file's tables that no material has.
[[nodiscard]] core::Result<std::vector<std::string>>
read_material_files(ModelData& model, std::string_view model_file, std::string_view folder_file);

// The cooked versions of `data`, which generate_lods has given its versions, made from the model
// file `source` with `options`.
[[nodiscard]] std::vector<std::byte> write_cooked_lods(const ModelData& data,
                                                      std::span<const std::byte> source,
                                                      const LodOptions& options);

// Gives `data`, parsed from `source` and with its tangents made, the versions cooked for it, as
// generate_lods would have. Fails, leaving `data` as it was, if they were made from another file,
// other options, or other geometry, which a change to the engine's model reading can cause.
[[nodiscard]] core::Result<void> apply_cooked_lods(ModelData& data,
                                                   std::span<const std::byte> cooked,
                                                   std::span<const std::byte> source,
                                                   const LodOptions& options);

// Adds simpler versions of each part to `data`, appending their indices after the others. Parts
// whose simplifier can't make them simpler enough get fewer, or none.
[[nodiscard]] core::Result<void> generate_lods(ModelData& data,
                                               mesh_simplifier::MeshSimplifier& simplifier,
                                               const LodOptions& options = {});

// Splits the parts of a model that stand still and have at least `min_triangles` into clusters, for
// renderers that draw them (ADR 0194). A module that makes none leaves the model as it is.
[[nodiscard]] core::Result<void> make_clusters(ModelData& data,
                                               mesh_clusterer::MeshClusterer& clusterer,
                                               std::uint32_t min_triangles);

// Gives the parts whose material has a normal map tangents, where their file had none, splitting
// vertices that need different tangents in different triangles. Parts that have tangents, or no
// normal map, are left as they are.
[[nodiscard]] core::Result<void> generate_tangents(ModelData& data,
                                                   tangent_generator::TangentGenerator& generator);

// Reads a PNG or JPEG.
[[nodiscard]] core::Result<ImageData> decode_image(std::span<const std::byte> file);

// Reads a file a model refers to, such as a texture, by its path relative to the model's folder.
using ModelFileReader =
    std::function<core::Result<std::vector<std::byte>>(std::string_view relative_path)>;

// Reads a binary glTF (.glb) file. Node transforms are baked into the vertices of static meshes,
// and only triangles with normals are accepted. Skins, joint weights and animations are read into
// a skeleton, skins and clips (ADR 0036): skinned meshes keep their own space, as glTF says, and
// meshes that hang from a joint without a skin follow that joint. Morph targets, with their names
// and weights, are read as shape keys (ADR 0198). Images are PNG, JPEG or KTX2, embedded or in
// files of their own, which `read_file` reads; textures with the KHR_texture_basisu extension use
// their KTX2 image. Materials keep their metallic-roughness factors and textures, normal map,
// occlusion and emission, with KHR_materials_emissive_strength, and their alpha mode, alpha cutoff
// and double-sidedness; every texture is read with the first texture coordinates. The first vertex
// colors, COLOR_0, are read for parts without a skin, for games' material shaders (ADR 0143), white
// where there are none; the standard surface leaves them out.
[[nodiscard]] core::Result<ModelData> parse_glb(std::span<const std::byte> file,
                                                const ModelFileReader& read_file = {});

// A material on the GPU, as the renderer module draws it. Missing textures are invalid handles.
using ModelMaterial = renderer::MeshMaterial;

// The game's shader for one of a model's materials (ADR 0143). Without one, the standard surface.
struct ModelMaterialShader {
    AssetRef<MaterialShader> shader;
    float moves = 0.0f;
    MaterialParameters parameters{};
};

// What of a model its shape keys move (ADR 0198): only the vertices of those parts, so that what
// changes each frame is small.
struct ModelShapes {
    // Their moves name `vertices`.
    std::vector<ModelShapeKey> keys;
    // At rest.
    std::vector<ModelVertex> vertices;
    // Of the parts below, until they are on the GPU.
    std::vector<std::uint32_t> indices;
    // For each of the model's parts, its indices and simpler versions over these vertices. Only
    // used where ModelPart::reshapes.
    struct Part {
        std::uint32_t first_index = 0;
        std::vector<renderer::MeshLod> lods;
    };
    std::vector<Part> parts;
};

// A model on the GPU, as used by runtime::MeshRenderer.
struct ModelAsset {
    GpuBuffer vertices;
    GpuBuffer indices;
    std::vector<GpuTexture> textures;
    std::vector<ModelMaterial> materials;
    std::vector<ModelPart> parts;
    // For animation (ADR 0036). The runtime's Animation builds its own form of these.
    ModelSkeleton skeleton{};
    std::vector<ModelSkin> skins{};
    std::vector<ModelClip> clips{};
    std::string cooked_clip_format{};
    // Each skin's matrices at rest, for drawing a skinned model nothing animates.
    std::vector<std::vector<core::Mat4>> rest_skinning{};
    // The game's shader for each material, or empty when the model uses none.
    std::vector<ModelMaterialShader> material_shaders{};
    // The file it came from, for reading it again, such as to work out the light of rooms
    // (ADR 0187). Empty for a model made by code.
    std::string path{};
    // The parts that have clusters, for renderers that draw them (ADR 0194).
    std::optional<GpuBuffer> clusters{};
    std::uint32_t cluster_vertices_at = 0;
    std::uint32_t cluster_triangles_at = 0;
    // For each material, which of its textures are streamed, and what keeps them so (ADR 0195).
    // Empty for a model whose textures are all whole.
    std::vector<StreamedMaterial> streamed_materials{};
    std::vector<StreamedTextures::Ticket> streamed{};
    // Without keys where the model has none. Faces draws them (ADR 0198), and without it, the model
    // keeps the shape it was made with.
    ModelShapes shapes{};
    std::optional<GpuBuffer> shape_indices{};
    // How many vertices there are.
    std::uint32_t vertex_count = 0;

    // A part's clusters, as the renderer takes them.
    [[nodiscard]] renderer::MeshClusters clusters_of(const ModelPart& part) const {
        if (!clusters.has_value() || part.cluster_count == 0) {
            return {};
        }
        return {.buffer = clusters->get(),
                .first = part.first_cluster,
                .count = part.cluster_count,
                .vertices_at = cluster_vertices_at,
                .triangles_at = cluster_triangles_at};
    }
};

// Puts a model on the GPU. Its cooked images, if any, are read with `decoder`, the project's
// texture decoder, and fail without one.
[[nodiscard]] core::Result<ModelAsset>
create_model_asset(rhi::Device& device, const ModelData& data,
                   texture_decoder::TextureDecoder* decoder = nullptr);

// create_model_asset in parts, for loading in the background (ADR 0170). First what any thread may
// do: the cooked images decoded, and each part's bounds.
struct PreparedModel {
    // One for each image, empty for one that isn't cooked.
    std::vector<TextureData> images;
    std::vector<ModelPart> parts;
    // One for each image, and nothing for one that is there whole. Empty when all are.
    std::vector<std::optional<StreamedImage>> streamed{};
    ModelShapes shapes{};
};
// With `stream_from` over 0, cooked images whose `file` is known, and that are larger than that,
// are decoded only from the level whose longer side is still at least that long (ADR 0195).
[[nodiscard]] core::Result<PreparedModel>
prepare_model(const rhi::Device& device, const ModelData& data,
              texture_decoder::TextureDecoder* decoder = nullptr, std::uint32_t stream_from = 0);

// Then what the main thread does, a buffer or a texture at a time. The same `data` and `prepared`
// go to every step, which frees the images it has used.
class ModelUpload {
public:
    explicit ModelUpload(rhi::Device& device) : m_device(device) {}

    // The model once it is all on the GPU, and nothing before.
    [[nodiscard]] core::Result<std::optional<ModelAsset>> step(const ModelData& data,
                                                               PreparedModel& prepared);

private:
    rhi::Device& m_device;
    std::optional<GpuBuffer> m_vertices;
    std::optional<GpuBuffer> m_indices;
    std::optional<GpuBuffer> m_clusters;
    std::optional<GpuBuffer> m_shape_indices;
    std::vector<GpuTexture> m_textures;
};

} // namespace dream::runtime
