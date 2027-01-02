#pragma once

#include "dream/core/math/matrix.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/platform/event.h"
#include "dream/renderer/scene_renderer.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/baked_light.h"
#include "dream/runtime/color_filter.h"
#include "dream/runtime/debug_lines.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/material_shader.h"
#include "dream/runtime/model.h"
#include "dream/runtime/world.h"
#include "dream/tile_map_format/tile_map_format.h"
#include "dream/ui/draw_list.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;
struct Plants;
struct SpriteScratch;

// Interface layers, drawn over the scene in this order.
// Interfaces drawn over the scene, in this order: the game's, the aiming cursor's (ADR 0075), and
// the developer tools'.
enum class UiLayer : std::uint8_t { Game, Cursor, Debug, Count };

// Looks along its entity's -Z axis, or at `target` if one is set. The world's camera with the
// highest priority draws it, the first of them when several share it, so a cutscene's camera or
// the editor's can take over without removing the others.
struct Camera {
    float vertical_fov_degrees = 60.0f;
    float z_near = 0.1f;
    float z_far = 500.0f;
    std::optional<core::Vec3> target;
    std::int32_t priority = 0;
};

// A texture from an image file, drawn in the world, such as particles' (ADR 0038). Load it with
// `app.assets().load<TextureAsset>("assets:/textures/smoke.png")` after Renderer::initialize, which
// registers its loader. Colors are sRGB. A cooked KTX2 file is used in place of the PNG when the
// build made one, which it does for images in a "textures" folder.
struct TextureAsset {
    GpuTexture texture;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// The same for an image that holds numbers in place of colors, such as a decal's normal map or a
// color grading's table, read as they are. Always from the PNG itself, uncompressed, so keep it out
// of a "textures" folder, whose images the build compresses as colors.
struct DataTextureAsset {
    GpuTexture texture;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// Draws a model at its entity's position. `tint` multiplies the model's own colors.
struct MeshRenderer {
    AssetRef<ModelAsset> model;
    core::Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    // Whether it is drawn into the shadow map, so it shadows what is behind it.
    bool casts_shadows = true;
    // Values in place of its materials' own, for the game's shaders that have them (ADR 0143).
    // Entities with any get draws of their own, so for many, prefer entity_values.
    MaterialParameters parameters{};
    // Two numbers that the game's shaders read as they like, such as how far a box has dissolved,
    // and two more (ADR 0156). Entities that differ in these alone are still drawn together.
    core::Vec2 entity_values{};
    core::Vec2 more_entity_values{};
    // Whether decals show on it, where the renderer draws them (ADR 0165). Models that move their
    // vertices with a skeleton never have them.
    bool takes_decals = true;
    // Whether it stands still, so that light is worked out with it in place (ADR 0187). Turn it off
    // for what the game moves or takes away, such as doors.
    bool in_baked_light = true;
};

// Sunlight. Only the first one in a world is used.
struct DirectionalLight {
    // The way the light travels.
    core::Vec3 direction{-0.4f, -1.0f, -0.5f};
    core::Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity = 1.3f;
    float ambient = 0.3f;
    // Whether it casts shadows, where the renderer draws them (ADR 0029).
    bool casts_shadows = true;
};

// Fog over the 3D scene (ADR 0146), such as a haze over what is far, or mist lying in a valley.
// Only the first one in a world is used, and a game may change it at any time.
//
//     [entities.mist.fog]
//     color = [0.75, 0.82, 0.9]     # Every setting is optional.
//     density = 0.03                # How much it thickens with each meter.
//     start = 8.0                   # Meters from the camera that stay clear.
//     height = 0.0                  # Where the density is as given,
//     falloff = 0.4                 # and how fast it thins above. 0 is the same at every height.
//     most = 0.9                    # Never hides more than this.
//     sky = 0.5                     # How much of it covers the sky overhead.
//     sun_color = [0.3, 0.2, 0.1]   # Added toward the sun.
//     scattering = 1.0              # How much of the lights' light shows in it (ADR 0164).
//     forwardness = 0.4             # From 0, seen alike from all sides, to near 1, toward the
//     light. reach = 64.0                  # How many meters from the camera it shows.
//
//     patchiness = 0.0              # 0 is even; at 1 some places have none (ADR 0186).
//     patch_size = 6.0              # In meters.
//     drift = [0.4, 0.0, 0.1]       # How the patches move, in meters each second.
//
// The last six only where the renderer draws light in fog, such as `forward_hd`.
struct Fog {
    core::Vec3 color{0.75f, 0.82f, 0.9f};
    float density = 0.03f;
    float start = 0.0f;
    float height = 0.0f;
    float falloff = 0.0f;
    float most = 1.0f;
    float sky = 0.5f;
    core::Vec3 sun_color{0.0f, 0.0f, 0.0f};
    float scattering = 0.0f;
    float forwardness = 0.4f;
    float reach = 64.0f;
    float patchiness = 0.0f;
    float patch_size = 6.0f;
    core::Vec3 drift{0.0f, 0.0f, 0.0f};
};

// Fog in one place, around its entity (ADR 0186): mist in a hollow, smoke under a ceiling, or
// something that comes closer. It turns, moves and scales with the entity. Only where the renderer
// draws light in fog, such as `forward_hd`, and only as far as the scene's fog has its `reach`.
//
//     [entities.hollow.fog_patch]   # Every setting is optional.
//     size = [4.0, 2.0, 4.0]        # In meters.
//     round = true                  # A ball that fills the size, or a box.
//     color = [1.0, 1.0, 1.0]       # Over the color of the scene's fog, if it has one.
//     glow = [0.0, 0.0, 0.0]        # The light it sends out by itself.
//     density = 0.3                 # How much it thickens with each meter.
//     edge = 0.6                    # How much of the way to its middle it thins out.
//     patchiness = 0.0              # As the fog's.
//     patch_size = 2.0
//     drift = [0.0, 0.0, 0.0]
struct FogPatch {
    core::Vec3 size{4.0f, 2.0f, 4.0f};
    bool round = true;
    core::Vec3 color{1.0f, 1.0f, 1.0f};
    core::Vec3 glow{0.0f, 0.0f, 0.0f};
    float density = 0.3f;
    float edge = 0.6f;
    float patchiness = 0.0f;
    float patch_size = 2.0f;
    core::Vec3 drift{0.0f, 0.0f, 0.0f};
};

// The scene's wind (ADR 0147), for the game's material shaders: leaves, grass, flags and water that
// read it all move together. It moves nothing by itself. Only the first one in a world is used, and
// a game may change it at any time.
//
//     [entities.breeze.wind]
//     direction = [1.0, 0.0, 0.4]   # Where it blows, along the ground.
//     strength = 1.0                # 1 is the wind that shaders are made for, 0 is none.
//     gusts = 0.5                   # From 0, steady, to 1, which dies down between gusts.
struct Wind {
    core::Vec3 direction{1.0f, 0.0f, 0.0f};
    float strength = 1.0f;
    float gusts = 0.5f;
};

// A light that shines every way from its entity's position, up to `range` meters (ADR 0037).
struct PointLight {
    core::Vec3 color{1.0f, 1.0f, 1.0f};
    // What a white matte surface facing it 1 m away reflects, in the sun's units; it falls off with
    // the square of the distance.
    float intensity = 1.0f;
    float range = 10.0f;
    // Whether it casts shadows, where the renderer draws them (ADR 0060). Off by default: each one
    // draws the scene's casters six times, once along each axis.
    bool casts_shadows = false;
    // Whether what it lights gives light on, where that is worked out beforehand (ADR 0187). Turn
    // it off for one that the game moves, or turns on and off.
    bool in_baked_light = true;
};

// A light that shines in a cone along its entity's -Z axis, as cameras look (ADR 0037).
struct SpotLight {
    core::Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;
    float range = 10.0f;
    // From the cone's middle, in degrees: full inside the inner angle, fading out to the outer.
    float inner_angle = 20.0f;
    float outer_angle = 35.0f;
    // Whether it casts shadows, where the renderer draws them (ADR 0059). Off by default: each
    // one draws the scene's casters again.
    bool casts_shadows = false;
    // A picture it shines through, as a slide in a projector, where the renderer has them, such as
    // `forward_hd` (ADR 0165): white where all its light passes. It fills the square around the
    // outer angle's cone, and turns with the entity.
    AssetRef<TextureAsset> pattern{};
    // As PointLight's.
    bool in_baked_light = true;
};

// A picture laid over the scene's surfaces, such as a stain, a crack or a poster, and lit as part
// of them, where the renderer draws them, such as `forward_hd` (ADR 0165). Its entity stands before
// the surface and points at it along -Z, as cameras and spot lights do; the picture's right is
// along +X and its top along +Y. Whatever is within `size` around the entity gets it, but skinned
// models and those with takes_decals off.
//
//     [entities.stain.decal]
//     texture = "assets:/textures/stain.png"           # Colors, with alpha where it doesn't cover.
//     normal_texture = "assets:/decals/stain_n.png"    # The rest are optional. Tangent-space
//     normal_scale = 1.0                               # normals, outside any "textures" folder.
//     size = [1.0, 1.0, 1.0]                           # Meters across, up, and in depth.
//     color = [1.0, 1.0, 1.0]
//     opacity = 1.0
//     roughness = 0.8                                  # Low for what is wet or glossy.
//     fade_angle = 75.0                                # Not on what is turned more than this.
//     order = 0                                        # Higher ones go over lower ones.
struct Decal {
    AssetRef<TextureAsset> texture{};
    AssetRef<DataTextureAsset> normal_texture{};
    float normal_scale = 1.0f;
    core::Vec3 size{1.0f, 1.0f, 1.0f};
    // Linear, with the opacity in w.
    core::Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    float roughness = 0.8f;
    // In degrees.
    float fade_angle = 75.0f;
    std::int32_t order = 0;
};

// How the scene's colors are finished, as a film's are, where the renderer does it, such as
// `forward_hd` (ADR 0166). The interface keeps its colors. Only the first one in a world is used,
// and a game may change it at any time, such as from one area to the next.
//
//     [entities.look.color_grading]
//     exposure = 0.0                # Every setting is optional. In stops: 1 is twice the light.
//     temperature = -0.2            # From -1, cold, to 1, warm.
//     tint = 0.0                    # From -1, green, to 1, magenta.
//     contrast = 1.1
//     saturation = 0.8              # 0 is black and white.
//     lift = [0.0, 0.0, 0.02]       # Added to the dark parts,
//     gamma = [1.0, 1.0, 1.0]       # the middle's power,
//     gain = [1.0, 0.98, 0.95]      # and a factor on the bright parts.
//     table = "assets:/grading/night.png"   # N squares of N by N, outside any "textures" folder.
//     table_strength = 1.0
struct ColorGrading {
    float exposure = 0.0f;
    float temperature = 0.0f;
    float tint = 0.0f;
    float contrast = 1.0f;
    float saturation = 1.0f;
    core::Vec3 lift{0.0f, 0.0f, 0.0f};
    core::Vec3 gamma{1.0f, 1.0f, 1.0f};
    core::Vec3 gain{1.0f, 1.0f, 1.0f};
    // The colors in place of others, as an image editor made them from a table that changes none:
    // see docs/guides/pc-graphics.md.
    AssetRef<DataTextureAsset> table{};
    float table_strength = 1.0f;
};

// The field of view to use so that `vertical_fov_radians` also fits on a narrow screen. On a
// portrait screen this widens the view, so a scene framed for landscape isn't cropped at the sides.
[[nodiscard]] float fitted_vertical_fov(float vertical_fov_radians, float aspect) noexcept;

// The camera that draws the world: the one with the highest priority. k_no_entity for none.
[[nodiscard]] Entity active_camera(const World& world);

// How the world's active camera sees it on a surface of `size`, as Renderer::render draws it.
struct CameraView {
    core::Mat4 view_projection;
    core::Vec3 eye;
    float z_near = 0.1f;
    float z_far = 100.0f;
};

// Nothing without a camera, or before the camera has a WorldTransform, or for an empty surface.
[[nodiscard]] std::optional<CameraView> camera_view(const World& world, platform::SurfaceSize size);

// A line from the camera's eye out through a pixel. `direction` has length 1.
struct CameraRay {
    core::Vec3 origin;
    core::Vec3 direction;
};

// The ray through `pixel`, in pixels from the surface's top left, such as the pointer's position.
// Pass it to Physics3D::cast_ray to find what the player pointed at.
[[nodiscard]] std::optional<CameraRay> camera_ray(const World& world, platform::SurfaceSize size,
                                                  core::Vec2 pixel);

struct ModelHit {
    Entity entity = k_no_entity;
    core::Vec3 point;
    float distance = 0.0f;
};

// The nearest model that a ray meets, such as the card under a finger, for models without a physics
// body; with one, Physics3D::cast_ray also knows their exact shape. A model counts as the boxes
// around its parts, moved, turned and scaled with it, and an animated one as it is at rest. A box
// that the ray starts inside is passed over, so a room around the camera isn't in the way. Give
// `pickable` to look only for some models, such as those that aren't scenery. Call it after
// World::update_transforms.
[[nodiscard]] std::optional<ModelHit> pick_model(const World& world, const CameraRay& ray,
                                                 const std::function<bool(Entity)>& pickable = {});

// The renderer module's shaders, loaded as one asset, so hot reloading reloads them all when one
// of their files changes.
struct RendererShaders {};

class Faces;
class Sight;

// Draws a World with the project's renderer module, chosen by its `renderer` list in dream.toml,
// such as `renderer = ["forward", "null"]` (ADR 0030). This class is the runtime's side: it gathers
// the camera, the light, the models, the debug lines and the interface layers from the world each
// frame, and the module draws them. Games call render from Game::on_render, between nothing else:
// the module starts and ends its render passes itself. The module's own settings, such as HDR and
// shadows, are in its documentation and the [renderer] table. When the project also lists a
// `mesh_simplifier`, models get simpler versions as they load, which the [lods] table sets out, for
// the module to draw far away (ADR 0032), and with a `mesh_clusterer`, detailed ones are split into
// clusters where the module draws those (ADR 0194). When it lists a `tangent_generator`, models
// with normal maps but no tangents get them as they load (ADR 0033); docs/guides/materials.md
// explains materials.
//
// initialize also lets scene files use the components "camera", "mesh" and "directional_light":
//
//     [entities.lamp.mesh]
//     model = "assets:/models/lamp.glb"
//     tint = [1.0, 0.8, 0.6]            # Optional.
//     casts_shadows = true              # Optional.
//     entity_values = [0.5, 0.0]        # Optional, for the game's material shaders (ADR 0143).
//     more_entity_values = [1.0, 0.0]   # Optional, two more for them.
//     takes_decals = true               # Optional: whether decals show on it (ADR 0165).
//     in_baked_light = true             # Optional: false for what the game moves (ADR 0187).
//
//     [entities.lamp.mesh.parameters]   # Optional, in place of the model's material file's.
//     strength = 0.4
//
//     [entities.main.camera]
//     vertical_fov = 60.0               # Optional, in degrees.
//     target = [0.0, 1.0, 0.0]          # Optional.
//
//     [entities.sun.directional_light]
//     direction = [-0.4, -1.0, -0.5]    # All optional.
//     color = [1.0, 1.0, 1.0]
//     intensity = 1.3
//     ambient = 0.3
//     casts_shadows = true
//
//     [entities.lamp.point_light]
//     color = [1.0, 0.6, 0.3]           # All optional.
//     intensity = 2.0
//     range = 6.0
//     casts_shadows = true              # Off by default (ADR 0060).
//     in_baked_light = true             # False for one that changes (ADR 0187). Spots have it too.
//
//     [entities.torch.spot_light]       # Points along the entity's -Z axis.
//     color = [1.0, 1.0, 1.0]           # All optional.
//     intensity = 8.0
//     range = 12.0
//     inner_angle = 20.0                # Degrees.
//     outer_angle = 35.0
//     casts_shadows = true              # Off by default (ADR 0059).
//     pattern = "assets:/textures/blinds.png"   # A picture it shines through (ADR 0165).
//
// Entities with a ParticleEmitter, which runtime::Particles moves on, are drawn too (ADR 0038), and
// 2D sprites and tile maps through a Camera2D, over the 3D scene (ADR 0039,
// dream/runtime/sprites.h): initialize also adds the components "camera_2d", "sprite",
// "sprite_animator", "tile_map" and "parallax" (ADR 0049), and "tile_map_file", for maps from map
// editors read by the game's tile_map_format module (ADR 0050, dream/runtime/tile_map_files.h). An
// "environment" (dream/runtime/environment.h) lights the scene from an HDR image of its
// surroundings (ADR 0040), a "fog" hides what is far, or lies low (ADR 0146),
// a "wind" moves what the game's material shaders have it move (ADR 0147), a "decal" lays a picture
// over surfaces (ADR 0165), a "color_grading" finishes the scene's colors (ADR 0166), and a
// "baked_light" lights a room with light worked out beforehand (ADR 0187).
//
// How many point and spot lights are drawn depends on the renderer module: `forward` takes the 16
// nearest, and `forward_plus` 256 (ADR 0037).
class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Creates the configured renderer module. Needs a graphics device, and must be called before
    // any scene that uses these components is loaded. Game::on_start is the place for it.
    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<renderer::SceneRenderer> backend);

    // Draws the world from its active camera, with its first light, its models, then the debug lines, which it clears,
    // and the interface layers over them. Without a camera, this draws only the interface layers
    // over the clear color.
    void render(const World& world, rhi::CommandList& commands, platform::SurfaceSize size,
                rhi::ClearColor clear_color = rhi::ClearColor{0.45f, 0.60f, 0.80f, 1.0f});

    // Filters everything drawn from the next frame on, the scene and the interface, such as for
    // color-blind players (ADR 0103). Costs a pass over the window, and nothing without one.
    void set_color_filter(const ColorFilter& filter) {
        m_color_filter = filter;
    }
    [[nodiscard]] const ColorFilter& color_filter() const noexcept {
        return m_color_filter;
    }

    // The time in seconds that the game's material shaders read (ADR 0143), in place of the App's
    // running_seconds: one a game keeps itself, to slow or stop the wind with everything else.
    // Without one again, the App's.
    void set_material_time(std::optional<double> seconds) {
        m_material_time = seconds;
    }

    // Leaves out what `sight` says the camera can't see, such as rooms behind closed doors
    // (ADR 0172); a Level gives its own with Level::sight. It must outlive this, or be replaced
    // with nullptr, for drawing everything in view, as at first.
    void set_sight(Sight* sight) noexcept {
        m_sight = sight;
    }

    // Draws the shapes that `faces` gives models (ADR 0198). Faces::initialize calls it. It must
    // outlive this, or be replaced with nullptr.
    void set_faces(Faces* faces) noexcept {
        m_faces = faces;
    }

    // How many parts, lights and decals the last frame left out for being out of sight.
    [[nodiscard]] std::uint32_t last_hidden_count() const noexcept {
        return m_hidden;
    }

    // Lines to draw over the next frame, such as Physics3D::debug_draw adds.
    [[nodiscard]] DebugLines& debug_lines() noexcept {
        return m_debug_lines;
    }

    // How many parts of models were drawn in the last call to render.
    [[nodiscard]] std::uint32_t last_draw_count() const noexcept {
        return m_last_stats.draws;
    }
    // Whether an upscaler made the last frame's scene as large as the window (ADR 0167).
    [[nodiscard]] bool was_upscaled() const noexcept {
        return m_last_stats.upscaled;
    }

    // Whether the last frame was shown after a picture made between it and the one before (ADR
    // 0204).
    [[nodiscard]] bool was_generated() const noexcept {
        return m_last_stats.generated;
    }

    // How many lights, the sun among them, had their shadows found by rays in the last frame (ADR
    // 0201), and how many parts of models those could hit.
    [[nodiscard]] std::uint32_t last_ray_traced_light_count() const noexcept {
        return m_last_stats.ray_lights;
    }
    [[nodiscard]] std::uint32_t last_ray_solid_count() const noexcept {
        return m_last_stats.ray_solids;
    }
    // Whether rays found the last frame's reflections, and its light between surfaces (ADR 0202).
    [[nodiscard]] bool has_ray_traced_reflections() const noexcept {
        return m_last_stats.ray_reflections;
    }
    [[nodiscard]] bool has_ray_traced_light() const noexcept {
        return m_last_stats.ray_light;
    }

    // How many rooms the last frame drew with light worked out beforehand (ADR 0187).
    [[nodiscard]] std::uint32_t last_baked_room_count() const noexcept {
        return m_last_stats.baked_rooms;
    }

    // How many copies of Plants the last frame gave the graphics card to choose from (ADR 0191), or
    // drew one by one where the renderer has no such choice.
    [[nodiscard]] std::uint32_t last_plant_count() const noexcept {
        return m_last_stats.crowd_copies + m_plants_as_meshes;
    }
    // How many stretches of water the last frame drew with waves (ADR 0193).
    [[nodiscard]] std::uint32_t last_water_count() const noexcept {
        return m_last_stats.water;
    }

    // The clusters of detailed models that the last frame drew in clusters, once for each pass,
    // before the graphics card left out those that weren't seen (ADR 0194).
    [[nodiscard]] std::uint32_t last_cluster_count() const noexcept {
        return m_last_stats.clusters;
    }

    // How many point and spot lights the last frame was lit with, and how many in view were left
    // out for being more than the renderer module takes (ADR 0037).
    [[nodiscard]] std::uint32_t last_light_count() const noexcept {
        return m_last_stats.lights;
    }
    [[nodiscard]] std::uint32_t last_dropped_light_count() const noexcept {
        return m_last_stats.lights_dropped;
    }

    // How many particles the last frame drew, and how many it left out for being more than the
    // renderer module takes in a frame (ADR 0038).
    [[nodiscard]] std::uint32_t last_particle_count() const noexcept {
        return m_last_stats.particles;
    }
    // How many trails the last frame drew, of particles and of moving entities (ADR 0057).
    [[nodiscard]] std::uint32_t last_trail_count() const noexcept {
        return m_last_stats.trails;
    }
    [[nodiscard]] std::uint32_t last_dropped_particle_count() const noexcept {
        return m_last_stats.particles_dropped;
    }

    // How many sprites the last frame drew, tiles of tile maps included (ADR 0039).
    [[nodiscard]] std::uint32_t last_sprite_count() const noexcept {
        return m_last_stats.sprites;
    }

    // How many draw commands the last call to render recorded for the scene and its shadows. Copies
    // of a model are drawn together (ADR 0031), so this is far below the parts drawn.
    [[nodiscard]] std::uint32_t last_draw_call_count() const noexcept {
        return m_last_stats.draw_calls;
    }

    // How many parts of models the last call to render drew with one of their simpler versions
    // (ADR 0032).
    [[nodiscard]] std::uint32_t last_simplified_count() const noexcept {
        return m_last_stats.simplified;
    }

    // How many parts of models the last call to render skipped, because they were out of view.
    [[nodiscard]] std::uint32_t last_culled_count() const noexcept {
        return m_last_stats.culled;
    }

    // How many debug lines the last call to render drew.
    [[nodiscard]] std::uint32_t last_line_count() const noexcept {
        return m_last_stats.lines;
    }

    // How many parts of models the last call to render drew into shadow maps, once for each
    // cascade.
    [[nodiscard]] std::uint32_t last_shadow_caster_count() const noexcept {
        return m_last_stats.shadow_casters;
    }

    // Draws `list` over the scene in every frame from now on, until replaced or cleared. The list
    // is copied, and moved by `offset` pixels. Textures it names come from ui_host().
    void set_ui_layer(UiLayer layer, const ui::DrawList& list, core::Vec2 offset = {});
    void clear_ui_layer(UiLayer layer);

    // Textures and files for interface backends. Valid after initialize.
    [[nodiscard]] ui::Host& ui_host() noexcept;

    // Destroys textures that interfaces released. It may wait for the GPU, so call it outside
    // on_render; DebugOverlay and UserInterface call it from their updates.
    void release_ui_textures();

    // How many interface draw commands the last call to render drew.
    [[nodiscard]] std::uint32_t last_ui_command_count() const noexcept {
        return m_last_stats.ui_commands;
    }

    // The module drawing, valid after initialize.
    [[nodiscard]] renderer::SceneRenderer* backend() const noexcept {
        return m_backend.get();
    }

    // The streamed textures (ADR 0195), or null when the project streams none.
    [[nodiscard]] const StreamedTextures* streamed_textures() const noexcept {
        return m_streamed.get();
    }

private:
    class UiTextures;

    // The module's number for a room's light, which it gets the first time. 0 for none.
    [[nodiscard]] renderer::BakedRoomId room_light(const BakedLightAsset& light);
    // Has the module let go of the light that nothing uses any more.
    void release_room_light();

    // Gives a part the game's shader for its material, if it has one, with the values of the
    // entity it is of.
    struct MaterialUse;
    void use_shader(const ModelAsset& model, const ModelPart& part, const MeshRenderer& mesh,
                    renderer::MeshDraw& draw, bool crowd);
    // How many pixels a meter covers at a distance from the camera.
    struct PixelsPerMeter;
    // Gathers the world's plants: as crowds, or where the renderer draws none, the nearest as
    // meshes.
    void gather_plants(const World& world, const renderer::View& view,
                       const PixelsPerMeter& pixels);
    void gather_water(const World& world);
    // Tells the streamed textures how much of them a part shows, and gives its material those that
    // are there.
    void stream_material(const ModelAsset& model, const ModelPart& part, float pixels_per_meter,
                         bool in_view, renderer::MeshMaterial& material);
    // Writes each material's parameters for the game's shaders, for the parts gathered in m_meshes.
    void place_material_parameters();

    App* m_app = nullptr;
    std::optional<double> m_material_time;
    Sight* m_sight = nullptr;
    Faces* m_faces = nullptr;
    std::uint32_t m_hidden = 0;
    // Before the backend, which draws with it, so it goes last.
    std::unique_ptr<upscaler::Upscaler> m_upscaler;
    std::unique_ptr<ray_scene::RayScene> m_ray_scene;
    std::unique_ptr<frame_generation::FrameGenerator> m_frame_generator;
    std::unique_ptr<renderer::SceneRenderer> m_backend;
    // Makes simpler versions of models as they load, when the project lists one.
    std::unique_ptr<mesh_simplifier::MeshSimplifier> m_simplifier;
    std::unique_ptr<mesh_clusterer::MeshClusterer> m_clusterer;
    std::unique_ptr<tangent_generator::TangentGenerator> m_tangents;
    // Null when the project lists no texture decoder for the platform.
    std::unique_ptr<texture_decoder::TextureDecoder> m_texture_decoder;
    // Streams models' textures, when the project lists a module for it. After the decoder, which it
    // uses on a thread of its own.
    std::unique_ptr<StreamedTextures> m_streamed;
    Subscription m_between_frames;
    double m_streamed_at = 0.0;
    // Reads map files from map editors, when the game lists a tile_map_format module (ADR 0050).
    std::unique_ptr<tile_map_format::TileMapFormat> m_tile_map_format;
    // After the backend, so the asset that reloads its shaders goes first.
    AssetRef<RendererShaders> m_shaders;
    std::unique_ptr<UiTextures> m_ui_textures;
    std::array<ui::DrawList, static_cast<std::size_t>(UiLayer::Count)> m_ui_layers;
    std::array<core::Vec2, static_cast<std::size_t>(UiLayer::Count)> m_ui_offsets{};
    DebugLines m_debug_lines;
    // Reused every frame, so gathering the scene allocates nothing once it has grown.
    std::vector<renderer::MeshDraw> m_meshes;
    // The parameters of the frame's material shaders (ADR 0143), and which parts use them.
    struct MaterialUse {
        // Into m_meshes, or for a crowd, m_crowds.
        std::size_t mesh = 0;
        bool crowd = false;
        const ModelMaterialShader* material = nullptr;
        // The entity's own, or null.
        const MaterialParameters* own = nullptr;
    };
    std::vector<MaterialUse> m_material_uses;
    std::vector<std::byte> m_material_bytes;
    std::vector<renderer::Crowd> m_crowds;
    struct PlantCell {
        float distance = 0.0f;
        const Plants* plants = nullptr;
        const renderer::CrowdCell* cell = nullptr;
    };
    std::vector<PlantCell> m_plant_cells;
    std::uint32_t m_plants_as_meshes = 0;
    std::vector<renderer::WaterSurface> m_water;
    std::vector<renderer::Light> m_lights;
    std::vector<std::pair<std::int32_t, renderer::Decal>> m_ordered_decals;
    std::vector<renderer::Decal> m_decals;
    std::vector<renderer::FogPatch> m_fog_patches;
    std::vector<renderer::BakedLight> m_baked_light;
    // The light of rooms that the module has, or refused, by where it is in memory.
    struct RoomLight {
        std::weak_ptr<const std::vector<std::byte>> texels;
        renderer::BakedRoomId id = 0;
    };
    std::unordered_map<const void*, RoomLight> m_room_light;
    std::vector<renderer::ParticleBatch> m_particles;
    std::vector<renderer::TrailBatch> m_trails;
    std::vector<renderer::SpriteQuad> m_sprite_quads;
    std::vector<renderer::SpriteBatch> m_sprite_batches;
    // Made in the constructor, where SpriteScratch is complete, as GCC requires.
    std::unique_ptr<SpriteScratch> m_sprite_scratch;
    renderer::FrameStats m_last_stats;
    ColorFilter m_color_filter;
};

} // namespace dream::runtime
