#include "dream/runtime/light_baking.h"

#include "dream/core/job_system.h"
#include "dream/core/log.h"
#include "dream/core/math/half.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/environment.h"
#include "dream/runtime/model.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/virtual_file_system.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace dream::runtime {
namespace {

using core::Mat4;
using core::Vec2;
using core::Vec3;
using core::Vec4;
using light_baker::k_distance_side;

constexpr float k_pi = 3.14159265358979f;
// Images are made this small at most, as light has no use for more.
constexpr std::uint32_t k_image_side = 64;
constexpr std::string_view k_assets = "assets:/";
// More points than this in a room take most of what a renderer has space for.
constexpr std::size_t k_most_points = 16384;
// A point that sees more backs of things than this is inside of something.
constexpr float k_buried = 0.25f;
// How much such a point still counts, for where there is no other.
constexpr float k_buried_weight = 0.001f;

struct Mesh {
    std::string path;
    Mat4 to_world;
    Vec4 tint;
};

struct Room {
    std::string file;
    Mat4 to_world;
    Vec3 half_size;
    std::array<std::uint32_t, 3> points{};
    float inset = 0.0f;
    bool picture = true;
    Vec3 eye;
};

Vec3 xyz(Vec4 v) {
    return {v.x, v.y, v.z};
}

float to_linear(float srgb) {
    return srgb <= 0.04045f ? srgb / 12.92f : std::pow((srgb + 0.055f) / 1.055f, 2.4f);
}

// An image in linear colors, each texel the average of those it stands for.
light_baker::Image shrink(const ImageData& image) {
    light_baker::Image small;
    small.width = std::clamp(image.width, 1u, k_image_side);
    small.height = std::clamp(image.height, 1u, k_image_side);
    small.texels.reserve(std::size_t{small.width} * small.height);
    std::array<float, 256> linear{};
    for (std::size_t value = 0; value < linear.size(); ++value) {
        const float share = static_cast<float>(value) / 255.0f;
        linear[value] = image.color ? to_linear(share) : share;
    }
    for (std::uint32_t y = 0; y < small.height; ++y) {
        const std::uint32_t top = y * image.height / small.height;
        const std::uint32_t bottom = std::max((y + 1) * image.height / small.height, top + 1);
        for (std::uint32_t x = 0; x < small.width; ++x) {
            const std::uint32_t left = x * image.width / small.width;
            const std::uint32_t right = std::max((x + 1) * image.width / small.width, left + 1);
            Vec4 sum{};
            for (std::uint32_t from_y = top; from_y < bottom; ++from_y) {
                for (std::uint32_t from_x = left; from_x < right; ++from_x) {
                    const std::byte* const texel =
                        image.pixels.data() + (std::size_t{from_y} * image.width + from_x) * 4;
                    sum.x += linear[std::to_integer<std::size_t>(texel[0])];
                    sum.y += linear[std::to_integer<std::size_t>(texel[1])];
                    sum.z += linear[std::to_integer<std::size_t>(texel[2])];
                    sum.w += static_cast<float>(std::to_integer<int>(texel[3])) / 255.0f;
                }
            }
            const float count = static_cast<float>((bottom - top) * (right - left));
            small.texels.push_back({sum.x / count, sum.y / count, sum.z / count, sum.w / count});
        }
    }
    return small;
}

// A model's part in the light, with its images already among the place's.
struct Source {
    ModelData data;
    std::vector<std::int32_t> images;
};

// An image's first level in plain colors. A cooked one is read with `textures`.
core::Result<light_baker::Image> read_image(const ImageData& image,
                                            texture_decoder::TextureDecoder* textures) {
    if (image.ktx2.empty()) {
        return shrink(image);
    }
    if (textures == nullptr) {
        return core::Error{core::ErrorCode::NotFound, "the project lists no texture_decoder"};
    }
    core::Result<texture_decoder::Decoded> plain = textures->decode_plain(image.ktx2);
    if (!plain.has_value()) {
        return plain.error();
    }
    return shrink(ImageData{.width = plain.value().desc.width,
                            .height = plain.value().desc.height,
                            .pixels = std::move(plain.value().pixels),
                            .color = plain.value().desc.format == rhi::TextureFormat::Rgba8Srgb});
}

core::Result<Source> read_source(const VirtualFileSystem& files,
                                 texture_decoder::TextureDecoder* textures, const std::string& path,
                                 light_baker::Place& place) {
    const auto file = files.read_on_any_thread(path);
    if (!file.has_value()) {
        return file.error();
    }
    const std::string folder = path.substr(0, path.rfind('/') + 1);
    core::Result<ModelData> data = parse_glb(
        file.value(), [&](std::string_view relative) -> core::Result<std::vector<std::byte>> {
            // The image itself, which the baker can read, or else the one the build cooked.
            auto image = files.read_on_any_thread(folder + std::string(relative));
            if (!image.has_value() && !relative.ends_with(".ktx2")) {
                return files.read_on_any_thread(
                    cooked_texture_path(folder + std::string(relative)));
            }
            return image;
        });
    if (!data.has_value()) {
        return data.error();
    }
    Source source{.data = std::move(data).value(), .images = {}};
    source.images.assign(source.data.images.size(), -1);
    const auto use = [&](int image) {
        if (image < 0 || source.images[static_cast<std::size_t>(image)] >= 0) {
            return;
        }
        const ImageData& from = source.data.images[static_cast<std::size_t>(image)];
        core::Result<light_baker::Image> small = read_image(from, textures);
        if (!small.has_value()) {
            DREAM_LOG_WARNING("Light is worked out without the image '{}' of '{}': {}", from.name,
                              path, small.error().message);
            return;
        }
        source.images[static_cast<std::size_t>(image)] =
            static_cast<std::int32_t>(place.images.size());
        place.images.push_back(std::move(small).value());
    };
    for (const ModelMaterialData& material : source.data.materials) {
        use(material.image);
        use(material.emissive_image);
    }
    source.data.images.clear();
    return source;
}

void add_mesh(const Source& source, const Mesh& mesh, light_baker::Place& place) {
    const Vec3 across = xyz(mesh.to_world.columns[0]);
    const Vec3 up = xyz(mesh.to_world.columns[1]);
    const Vec3 along = xyz(mesh.to_world.columns[2]);
    const bool mirrored = core::dot(core::cross(across, up), along) < 0.0f;
    const auto first_surface = static_cast<std::uint32_t>(place.surfaces.size());
    const auto image = [&](int index) {
        return index < 0 ? -1 : source.images[static_cast<std::size_t>(index)];
    };
    for (const ModelMaterialData& material : source.data.materials) {
        place.surfaces.push_back(
            {.color = {material.base_color.x * mesh.tint.x, material.base_color.y * mesh.tint.y,
                       material.base_color.z * mesh.tint.z},
             .glow = material.emissive,
             .image = image(material.image),
             .glow_image = image(material.emissive_image),
             .cutoff =
                 material.alpha_mode == renderer::AlphaMode::Mask ? material.alpha_cutoff : 0.0f,
             .double_sided = material.double_sided});
    }
    const auto first_vertex = static_cast<std::uint32_t>(place.vertices.size());
    for (const ModelVertex& vertex : source.data.vertices) {
        place.vertices.push_back(
            {.position = core::transform_point(mesh.to_world, vertex.position), .uv = vertex.uv});
    }
    for (const ModelPart& part : source.data.parts) {
        if (part.skin >= 0 ||
            source.data.materials[part.material].alpha_mode == renderer::AlphaMode::Blend) {
            continue;
        }
        for (std::uint32_t index = 0; index + 2 < part.index_count; index += 3) {
            const auto corner = [&](std::uint32_t which) {
                return first_vertex + source.data.indices[part.first_index + index + which];
            };
            light_baker::Triangle triangle{.corners = {corner(0), corner(1), corner(2)},
                                           .surface = first_surface + part.material};
            if (mirrored) {
                std::swap(triangle.corners[1], triangle.corners[2]);
            }
            place.triangles.push_back(triangle);
        }
    }
}

// The way at the middle of a picture's texel, as environment.slang maps directions to images.
Vec3 way_at(std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height) {
    const float around =
        ((static_cast<float>(x) + 0.5f) / static_cast<float>(width) - 0.5f) * 2.0f * k_pi;
    const float down = (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * k_pi;
    return {std::sin(down) * std::sin(around), std::cos(down), -std::sin(down) * std::cos(around)};
}

// Looks up a sky, as wide around as it goes.
Vec3 sky_light(const HdrImage& sky, Vec3 way) {
    const float u = std::atan2(way.x, -way.z) / (2.0f * k_pi) + 0.5f;
    const float v = std::acos(std::clamp(way.y, -1.0f, 1.0f)) / k_pi;
    const float x = u * static_cast<float>(sky.width) - 0.5f;
    const float y = std::clamp(v * static_cast<float>(sky.height) - 0.5f, 0.0f,
                               static_cast<float>(sky.height - 1));
    const float left = std::floor(x);
    const float top = std::floor(y);
    const auto at = [&](float column, float row) {
        const auto width = static_cast<std::int64_t>(sky.width);
        const std::int64_t wrapped = ((static_cast<std::int64_t>(column) % width) + width) % width;
        const std::int64_t clamped =
            std::min<std::int64_t>(static_cast<std::int64_t>(row), std::int64_t{sky.height} - 1);
        const float* const texel =
            sky.pixels.data() + static_cast<std::size_t>(clamped * width + wrapped) * 3;
        return Vec3{texel[0], texel[1], texel[2]};
    };
    return core::lerp(core::lerp(at(left, top), at(left + 1.0f, top), x - left),
                      core::lerp(at(left, top + 1.0f), at(left + 1.0f, top + 1.0f), x - left),
                      y - top);
}

// Rows of Rgba16Float, as renderer/baked_light.h lays them out.
class Texels {
public:
    explicit Texels(std::uint32_t rows)
        : m_bytes(std::size_t{rows} * renderer::k_baked_width * renderer::k_baked_texel_bytes) {}

    void set(std::uint32_t x, std::uint32_t y, Vec3 color, float w) {
        const std::array<std::uint16_t, 4> half{core::to_half(color.x), core::to_half(color.y),
                                                core::to_half(color.z), core::to_half(w)};
        std::memcpy(m_bytes.data() + (std::size_t{y} * renderer::k_baked_width + x) *
                                         renderer::k_baked_texel_bytes,
                    half.data(), sizeof(half));
    }
    [[nodiscard]] std::vector<std::byte> take() {
        return std::move(m_bytes);
    }

private:
    std::vector<std::byte> m_bytes;
};

// Gives points inside of things the light of those beside them, so that the light between points
// doesn't fade into walls.
void fill_buried(const Room& room, std::vector<light_baker::Probe>& probes,
                 std::vector<bool>& buried) {
    std::vector<bool> empty = buried;
    const auto [across, up, along] = room.points;
    const auto at = [&](std::uint32_t x, std::uint32_t y, std::uint32_t z) {
        return std::size_t{x} + std::size_t{across} * (y + std::size_t{up} * z);
    };
    bool more = true;
    while (more) {
        more = false;
        const std::vector<bool> before = empty;
        for (std::uint32_t z = 0; z < along; ++z) {
            for (std::uint32_t y = 0; y < up; ++y) {
                for (std::uint32_t x = 0; x < across; ++x) {
                    if (!before[at(x, y, z)]) {
                        continue;
                    }
                    std::array<Vec3, 4> sum{};
                    float count = 0.0f;
                    const auto add = [&](bool there, std::size_t index) {
                        if (there && !before[index]) {
                            for (std::size_t part = 0; part < sum.size(); ++part) {
                                sum[part] = sum[part] + probes[index].light[part];
                            }
                            count += 1.0f;
                        }
                    };
                    add(x > 0, at(x, y, z) - 1);
                    add(x + 1 < across, at(x, y, z) + 1);
                    add(y > 0, at(x, y, z) - across);
                    add(y + 1 < up, at(x, y, z) + across);
                    add(z > 0, at(x, y, z) - std::size_t{across} * up);
                    add(z + 1 < along, at(x, y, z) + std::size_t{across} * up);
                    if (count > 0.0f) {
                        for (std::size_t part = 0; part < sum.size(); ++part) {
                            probes[at(x, y, z)].light[part] = sum[part] / count;
                        }
                        empty[at(x, y, z)] = false;
                        more = true;
                    }
                }
            }
        }
    }
}

void write_points(const std::vector<light_baker::Probe>& probes, const std::vector<bool>& buried,
                  std::uint32_t first_row, Texels& texels) {
    constexpr auto k_side = static_cast<std::int32_t>(k_distance_side);
    static_assert(k_distance_side + 2 == renderer::k_baked_point_side);
    for (std::size_t index = 0; index < probes.size(); ++index) {
        const light_baker::Probe& probe = probes[index];
        const auto place = static_cast<std::uint32_t>(index);
        const std::uint32_t left =
            place % renderer::k_baked_points_across * renderer::k_baked_point_side;
        const std::uint32_t top =
            first_row + place / renderer::k_baked_points_across * renderer::k_baked_point_rows;
        for (std::int32_t y = -1; y <= k_side; ++y) {
            for (std::int32_t x = -1; x <= k_side; ++x) {
                // Over an edge, the unfolded ball goes on from the other half of the same edge.
                std::int32_t from_x = x;
                std::int32_t from_y = y;
                if (x < 0 || x >= k_side) {
                    from_x = x < 0 ? 0 : k_side - 1;
                    from_y = k_side - 1 - from_y;
                }
                if (y < 0 || y >= k_side) {
                    from_y =
                        x < 0 || x >= k_side ? (y < 0 ? k_side - 1 : 0) : (y < 0 ? 0 : k_side - 1);
                    from_x = k_side - 1 - from_x;
                }
                const Vec2 seen =
                    probe.distances[static_cast<std::size_t>(from_y * k_side + from_x)];
                texels.set(left + static_cast<std::uint32_t>(x + 1),
                           top + static_cast<std::uint32_t>(y + 1), {seen.x, seen.y, 0.0f}, 1.0f);
            }
        }
        for (std::uint32_t part = 0; part < 4; ++part) {
            const float counts = part > 0 ? 1.0f : buried[index] ? k_buried_weight : 1.0f;
            texels.set(left + part, top + renderer::k_baked_point_side, probe.light[part], counts);
        }
    }
}

// The picture's levels side by side, each with an edge of its own texels from across.
void write_picture(const TextureData& prefiltered, Texels& texels) {
    std::size_t from = 0;
    for (std::uint32_t level = 0; level < renderer::k_baked_picture_levels; ++level) {
        const auto width = static_cast<std::int32_t>(renderer::k_baked_picture_width >> level);
        const std::int32_t height = width / 2;
        const std::uint32_t left = renderer::baked_picture_left(level);
        for (std::int32_t y = -1; y <= height; ++y) {
            for (std::int32_t x = -1; x <= width; ++x) {
                const std::int32_t row = std::clamp(y, 0, height - 1);
                const std::int32_t column = (x + width) % width;
                std::array<std::uint16_t, 4> half{};
                std::memcpy(half.data(),
                            prefiltered.pixels.data() + from +
                                static_cast<std::size_t>(row * width + column) * sizeof(half),
                            sizeof(half));
                texels.set(
                    left + static_cast<std::uint32_t>(x + 1), static_cast<std::uint32_t>(y + 1),
                    {core::from_half(half[0]), core::from_half(half[1]), core::from_half(half[2])},
                    1.0f);
            }
        }
        from += static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 8;
    }
}

} // namespace

struct LightBaking::Asked {
    std::vector<Mesh> meshes;
    std::vector<light_baker::Lamp> lamps;
    std::optional<light_baker::Sun> sun;
    // Without one, `around` comes from everywhere.
    HdrImage sky;
    float sky_strength = 1.0f;
    float sky_turn = 0.0f;
    Vec3 around;
    std::vector<Room> rooms;
    light_baker::Effort effort;
    std::uint32_t picture_rays = 256;
};

struct LightBaking::Progress {
    std::atomic<bool> stopped = false;
    std::atomic<std::uint64_t> done = 0;
    std::atomic<std::uint64_t> all = 1;
};

LightBaking::LightBaking() = default;

LightBaking::~LightBaking() {
    stop();
}

core::Result<void> LightBaking::initialize(App& app) {
    auto module = app.create_module<light_baker::LightBaker>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, std::move(module).value());
}

core::Result<void> LightBaking::initialize(App& app,
                                           std::unique_ptr<light_baker::LightBaker> module) {
    if (module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "LightBaking needs a light_baker"};
    }
    const auto whole = [&](std::string_view name, std::uint32_t fallback, std::int64_t most,
                           std::uint32_t& into) -> core::Result<void> {
        const std::string key = std::format("light_baking.{}", name);
        const std::int64_t value = app.config().get_int(key).value_or(fallback);
        if (value < 1 || value > most) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be from 1 to {}", key, most)};
        }
        into = static_cast<std::uint32_t>(value);
        return {};
    };
    light_baker::Effort effort;
    std::uint32_t picture_rays = 0;
    for (const core::Result<void>& read :
         {whole("rays", 2048, 65536, effort.rays), whole("bounces", 4, 64, effort.bounces),
          whole("picture_rays", 256, 65536, picture_rays)}) {
        if (!read.has_value()) {
            return read;
        }
    }
    stop();
    m_textures.reset();
    if (app.has_module<texture_decoder::TextureDecoder>()) {
        auto textures = app.create_module<texture_decoder::TextureDecoder>();
        if (!textures.has_value()) {
            return textures.error();
        }
        m_textures = std::move(textures).value();
    }
    m_effort = effort;
    m_picture_rays = picture_rays;
    m_module = std::move(module);
    m_files = &app.files();
    return {};
}

core::Result<void> LightBaking::start(const World& world) {
    if (m_module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "LightBaking isn't initialized"};
    }
    const Registry& registry = world.registry();
    auto asked = std::make_shared<Asked>();
    asked->effort = m_effort;
    asked->picture_rays = m_picture_rays;
    std::uint64_t work = 0;
    for (const auto [entity, transform, light] :
         registry.view<const WorldTransform, const BakedLight>().each()) {
        if (std::ranges::any_of(asked->rooms,
                                [&](const Room& room) { return room.file == light.file; })) {
            continue; // A copy of a room, which has the same light.
        }
        Room room{.file = light.file,
                  .to_world = room_to_world(transform.matrix),
                  .half_size = light.size * 0.5f,
                  .picture = light.reflections,
                  .eye = light.reflection_from};
        const float shortest = std::min({light.size.x, light.size.y, light.size.z});
        room.inset = std::min({0.15f, light.spacing * 0.25f, shortest * 0.25f});
        std::size_t points = 1;
        const std::array<float, 3> size{light.size.x, light.size.y, light.size.z};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const float gaps = std::ceil((size[axis] - 2.0f * room.inset) / light.spacing - 0.01f);
            room.points[axis] = static_cast<std::uint32_t>(std::clamp(gaps, 1.0f, 1023.0f)) + 1;
            points *= room.points[axis];
        }
        if (points > k_most_points) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("The room of '{}' has {} points, more than {}: raise its spacing, or "
                            "make it several rooms",
                            light.file, points, k_most_points)};
        }
        const Vec3 outside{std::abs(room.eye.x) - room.half_size.x,
                           std::abs(room.eye.y) - room.half_size.y,
                           std::abs(room.eye.z) - room.half_size.z};
        if (std::max({outside.x, outside.y, outside.z}) >= 0.0f) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("The 'reflection_from' of '{}' is outside its room", light.file)};
        }
        work += points * m_effort.rays;
        work += room.picture ? std::uint64_t{renderer::k_baked_picture_width} *
                                   (renderer::k_baked_picture_width / 2) * m_picture_rays
                             : 0;
        asked->rooms.push_back(std::move(room));
    }
    if (asked->rooms.empty()) {
        return core::Error{core::ErrorCode::NotFound, "No entity has a baked_light"};
    }

    for (const auto [entity, transform, mesh] :
         registry.view<const WorldTransform, const MeshRenderer>().each()) {
        if (mesh.model == nullptr || !mesh.in_baked_light || !mesh.casts_shadows) {
            continue;
        }
        const RigidBody3D* const body = registry.try_get<RigidBody3D>(entity);
        if (body != nullptr && body->desc.motion != physics3d::MotionType::Static) {
            continue;
        }
        if (mesh.model->path.empty()) {
            DREAM_LOG_WARNING("Light is worked out without a model that was made by code");
            continue;
        }
        asked->meshes.push_back(
            {.path = mesh.model->path, .to_world = transform.matrix, .tint = mesh.tint});
    }
    for (const auto [entity, transform, light] :
         registry.view<const WorldTransform, const PointLight>().each()) {
        if (light.in_baked_light) {
            asked->lamps.push_back({.position = core::transform_point(transform.matrix, Vec3{}),
                                    .light = light.color * light.intensity,
                                    .range = light.range,
                                    .direction = std::nullopt});
        }
    }
    for (const auto [entity, transform, light] :
         registry.view<const WorldTransform, const SpotLight>().each()) {
        const Vec3 forward = core::transform_direction(transform.matrix, Vec3{0.0f, 0.0f, -1.0f});
        if (light.in_baked_light && core::length(forward) > 0.0f) {
            asked->lamps.push_back({.position = core::transform_point(transform.matrix, Vec3{}),
                                    .light = light.color * light.intensity,
                                    .range = light.range,
                                    .direction = core::normalized(forward),
                                    .inner_cosine = std::cos(core::radians(light.inner_angle)),
                                    .outer_cosine = std::cos(core::radians(light.outer_angle))});
        }
    }
    const auto suns = registry.view<const DirectionalLight>();
    if (const Entity entity = suns.front(); entity != k_no_entity) {
        const DirectionalLight& sun = suns.get<const DirectionalLight>(entity);
        if (core::length(sun.direction) > 0.0f && sun.intensity > 0.0f) {
            asked->sun = light_baker::Sun{.to_sun = core::normalized(sun.direction * -1.0f),
                                          .light = sun.color * sun.intensity};
        }
        asked->around = Vec3{sun.ambient, sun.ambient, sun.ambient};
    }
    const auto skies = registry.view<const EnvironmentLight>();
    if (const Entity entity = skies.front(); entity != k_no_entity) {
        const EnvironmentLight& sky = skies.get<const EnvironmentLight>(entity);
        if (sky.map && !sky.map->surroundings.pixels.empty()) {
            asked->sky = sky.map->surroundings;
            asked->sky_strength = sky.intensity;
            asked->sky_turn = core::radians(sky.rotation_degrees);
        }
    }

    stop();
    m_made.clear();
    m_progress = std::make_shared<Progress>();
    m_progress->all = std::max<std::uint64_t>(work, 1);
    m_work = std::async(std::launch::async, [module = m_module.get(), textures = m_textures.get(),
                                             files = m_files, asked, progress = m_progress] {
        return LightBaking::work(*module, textures, *files, *asked, *progress);
    });
    return {};
}

core::Result<std::vector<LightBaking::Made>>
LightBaking::work(light_baker::LightBaker& module, texture_decoder::TextureDecoder* textures,
                  const VirtualFileSystem& files, const Asked& asked, Progress& progress) {
    DREAM_PROFILE_ZONE("Bake light");
    light_baker::Place whole;
    std::map<std::string, std::optional<Source>> sources;
    for (const Mesh& mesh : asked.meshes) {
        auto [found, added] = sources.try_emplace(mesh.path);
        if (added) {
            core::Result<Source> source = read_source(files, textures, mesh.path, whole);
            if (source.has_value()) {
                found->second = std::move(source).value();
            } else {
                DREAM_LOG_WARNING("Light is worked out without '{}': {}", mesh.path,
                                  source.error().message);
            }
        }
        if (found->second.has_value()) {
            add_mesh(*found->second, mesh, whole);
        }
    }
    sources.clear();
    whole.around = asked.around;

    core::JobSystem jobs;
    std::vector<Made> made;
    // One for each way that rooms are turned, as each keeps its light in axes of its own.
    std::vector<std::pair<Mat4, std::unique_ptr<light_baker::LitPlace>>> lit;
    for (const Room& room : asked.rooms) {
        Mat4 turn = room.to_world;
        turn.columns[3] = {0.0f, 0.0f, 0.0f, 1.0f};
        const Mat4 turn_back = core::transpose(turn);
        const auto same = [&](const auto& entry) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (core::length(xyz(entry.first.columns[axis]) - xyz(turn.columns[axis])) >
                    1e-4f) {
                    return false;
                }
            }
            return true;
        };
        auto found = std::ranges::find_if(lit, same);
        if (found == lit.end()) {
            light_baker::Place place = whole;
            for (light_baker::Vertex& vertex : place.vertices) {
                vertex.position = core::transform_point(turn_back, vertex.position);
            }
            place.lamps = asked.lamps;
            for (light_baker::Lamp& lamp : place.lamps) {
                lamp.position = core::transform_point(turn_back, lamp.position);
                if (lamp.direction.has_value()) {
                    lamp.direction = core::transform_direction(turn_back, *lamp.direction);
                }
            }
            place.sun = asked.sun;
            if (place.sun.has_value()) {
                place.sun->to_sun = core::transform_direction(turn_back, place.sun->to_sun);
            }
            if (!asked.sky.pixels.empty()) {
                place.sky.width = asked.sky.width;
                place.sky.height = asked.sky.height;
                const float cosine = std::cos(asked.sky_turn);
                const float sine = std::sin(asked.sky_turn);
                for (std::uint32_t y = 0; y < asked.sky.height; ++y) {
                    for (std::uint32_t x = 0; x < asked.sky.width; ++x) {
                        const Vec3 way = core::transform_direction(
                            turn, way_at(x, y, asked.sky.width, asked.sky.height));
                        // As environment.slang turns it.
                        const Vec3 light =
                            sky_light(asked.sky, {way.x * cosine - way.z * sine, way.y,
                                                  way.x * sine + way.z * cosine}) *
                            asked.sky_strength;
                        place.sky.texels.push_back({light.x, light.y, light.z, 1.0f});
                    }
                }
            }
            core::Result<std::unique_ptr<light_baker::LitPlace>> made_lit =
                module.light(std::move(place));
            if (!made_lit.has_value()) {
                return made_lit.error();
            }
            lit.emplace_back(turn, std::move(made_lit).value());
            found = std::prev(lit.end());
        }
        const light_baker::LitPlace& place = *found->second;
        const Vec3 middle = core::transform_point(turn_back, xyz(room.to_world.columns[3]));

        const Vec3 reach = room.half_size - Vec3{room.inset, room.inset, room.inset};
        const auto [across, up, along] = room.points;
        const Vec3 apart{2.0f * reach.x / static_cast<float>(across - 1),
                         2.0f * reach.y / static_cast<float>(up - 1),
                         2.0f * reach.z / static_cast<float>(along - 1)};
        std::vector<Vec3> points;
        points.reserve(std::size_t{across} * up * along);
        for (std::uint32_t z = 0; z < along; ++z) {
            for (std::uint32_t y = 0; y < up; ++y) {
                for (std::uint32_t x = 0; x < across; ++x) {
                    points.push_back(middle - reach +
                                     Vec3{apart.x * static_cast<float>(x),
                                          apart.y * static_cast<float>(y),
                                          apart.z * static_cast<float>(z)});
                }
            }
        }
        light_baker::Effort effort = asked.effort;
        // Farther than any surface that a point lights is from it.
        effort.farthest = 1.5f * core::length(apart);
        std::vector<light_baker::Probe> probes(points.size());
        jobs.parallel_for(points.size(), 4, [&](std::size_t from, std::size_t to) {
            if (progress.stopped) {
                return;
            }
            place.gather(std::span<const Vec3>(points).subspan(from, to - from), effort,
                         std::span(probes).subspan(from, to - from));
            progress.done += (to - from) * effort.rays;
        });
        std::vector<bool> buried(probes.size());
        for (std::size_t index = 0; index < probes.size(); ++index) {
            buried[index] = probes[index].buried > k_buried;
        }
        fill_buried(room, probes, buried);

        const std::uint32_t picture_rows = room.picture ? renderer::k_baked_picture_rows : 0;
        Texels texels(picture_rows + renderer::baked_point_rows(room.points));
        write_points(probes, buried, picture_rows, texels);
        if (room.picture) {
            constexpr std::uint32_t k_width = renderer::k_baked_picture_width;
            constexpr std::uint32_t k_height = k_width / 2;
            std::vector<Vec3> ways;
            ways.reserve(std::size_t{k_width} * k_height);
            for (std::uint32_t y = 0; y < k_height; ++y) {
                for (std::uint32_t x = 0; x < k_width; ++x) {
                    ways.push_back(way_at(x, y, k_width, k_height));
                }
            }
            std::vector<Vec3> light(ways.size());
            light_baker::Effort look = asked.effort;
            look.rays = asked.picture_rays;
            jobs.parallel_for(ways.size(), 64, [&](std::size_t from, std::size_t to) {
                if (progress.stopped) {
                    return;
                }
                place.look(middle + room.eye, std::span<const Vec3>(ways).subspan(from, to - from),
                           look, std::span(light).subspan(from, to - from));
                progress.done += (to - from) * look.rays;
            });
            HdrImage picture{k_width, k_height, {}};
            picture.pixels.reserve(light.size() * 3);
            for (const Vec3& texel : light) {
                picture.pixels.insert(picture.pixels.end(), {texel.x, texel.y, texel.z});
            }
            if (!progress.stopped) {
                write_picture(prefilter_environment(picture, &jobs), texels);
            }
        }
        if (progress.stopped) {
            return std::vector<Made>{};
        }
        made.push_back(
            {.file = room.file,
             .light = std::make_shared<const BakedLightAsset>(BakedLightAsset{
                 .room = {.points = room.points,
                          .picture = room.picture,
                          .texels = std::make_shared<const std::vector<std::byte>>(texels.take())},
                 .half_size = room.half_size,
                 .inset = room.inset,
                 .eye = room.eye})});
    }
    return made;
}

bool LightBaking::update(World& world) {
    if (!m_work.valid() || m_work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return false;
    }
    core::Result<std::vector<Made>> made = m_work.get();
    if (!made.has_value()) {
        DREAM_LOG_ERROR("The light can't be worked out: {}", made.error().message);
        return false;
    }
    m_made = std::move(made).value();
    for (const Made& one : m_made) {
        const AssetRef<BakedLightAsset> map(one.light);
        for (const auto [entity, light] : world.registry().view<BakedLight>().each()) {
            if (light.file == one.file) {
                light.map = map;
            }
        }
    }
    return true;
}

void LightBaking::wait() const {
    if (m_work.valid()) {
        m_work.wait();
    }
}

float LightBaking::progress() const noexcept {
    if (m_progress == nullptr) {
        return 0.0f;
    }
    return static_cast<float>(static_cast<double>(m_progress->done.load()) /
                              static_cast<double>(m_progress->all.load()));
}

void LightBaking::stop() {
    if (m_work.valid()) {
        m_progress->stopped = true;
        m_work.wait();
        m_work = {};
    }
}

core::Result<std::size_t> LightBaking::save(const std::filesystem::path& folder) const {
    std::size_t written = 0;
    for (const Made& one : m_made) {
        if (!one.file.starts_with(k_assets)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' isn't an \"assets:/\" file, so the room's light "
                                           "can't be saved there",
                                           one.file)};
        }
        const std::filesystem::path relative =
            std::filesystem::path(one.file.substr(k_assets.size())).lexically_normal();
        if (relative.empty() || relative.has_root_path() || *relative.begin() == "..") {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' isn't in the assets", one.file)};
        }
        const std::filesystem::path path = folder / relative;
        std::error_code failed;
        std::filesystem::create_directories(path.parent_path(), failed);
        const std::vector<std::byte> bytes = write_baked_light(*one.light);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) {
            return core::Error{core::ErrorCode::Unknown,
                               std::format("Can't write '{}'", path.string())};
        }
        ++written;
    }
    return written;
}

} // namespace dream::runtime
