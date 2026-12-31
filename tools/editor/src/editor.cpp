// The editor (ADR 0046): a program built on the engine that edits a project's scene files. Its
// panels are editor_panel modules, drawn with the debug interface over a scene view, where the
// renderer draws the scene from a camera of the editor's own.
//
//     dream_editor <project folder>       Opens the project's first scene.
//     dream_editor <scene file>           Opens that scene, or prefab, of the project it is in.
//
// A project's dream.toml may say what the editor opens and how Play builds and starts the game:
//
//     [editor]
//     scene = "assets:/scenes/main.toml"   # The default.
//     build = "build/windows-debug"        # The build folder, from the project's; the default.
//     game = "my_game"                     # The game's target; the project folder's name.
//     assets = ["assets", "../shared"]     # Its asset folders, as its build's ASSETS lists them,
//                                          # later ones over earlier ones. ["assets"] by default.
//
// Play saves the scene, builds the game with CMake and starts it. While it runs, each save builds
// its assets again, which its hot reload picks up: models and textures reload by themselves, and a
// game that handles ScenesChanged loads its scene again.

#include "editor_scene.h"
#include "editor_process.h"

#include "dream/core/log.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/quaternion.h"
#include "dream/editor_panel/editor_panel.h"
#include "dream/editor_tool/editor_tool.h"
#include "dream/platform/event.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/light_baking.h"
#include "dream/runtime/model.h"
#include "dream/runtime/particles.h"
#include "dream/runtime/plants.h"
#include "dream/runtime/program.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/skies.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/water.h"
#include "dream/runtime/world.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

using namespace dream;
using core::Vec2;
using core::Vec3;
using core::Vec4;

namespace {

constexpr float k_panel_width = 380.0f;
constexpr float k_toolbar_height = 124.0f;
constexpr float k_margin = 8.0f;
// Above any camera a scene would give, so the editor's draws the view.
constexpr std::int32_t k_editor_camera_priority = 1 << 30;
constexpr float k_editor_fov_degrees = 50.0f;

#ifdef _WIN32
constexpr std::string_view k_program_suffix = ".exe";
constexpr std::string_view k_default_build = "build/windows-debug";
#else
constexpr std::string_view k_program_suffix = "";
constexpr std::string_view k_default_build = "build/linux-debug";
#endif

// Where a project is and how to build and run its game.
struct Project {
    fs::path folder;
    fs::path scene;
    fs::path build;
    std::string game;
    // In the order the build merges them, so later ones win.
    std::vector<fs::path> assets;
};

std::optional<std::string> read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The project from the command line: its folder, or a scene file inside one.
core::Result<Project> find_project(std::string_view argument) {
    std::error_code error;
    fs::path given = fs::absolute(fs::path(std::string(argument)), error).lexically_normal();
    std::optional<fs::path> scene;
    if (fs::is_regular_file(given, error) && given.extension() == ".toml" &&
        given.filename() != "dream.toml") {
        scene = given;
        given = given.parent_path();
    }
    fs::path folder = given;
    while (!fs::exists(folder / "dream.toml", error)) {
        if (!folder.has_parent_path() || folder.parent_path() == folder) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("No dream.toml in '{}' or above it", given.string())};
        }
        folder = folder.parent_path();
    }

    Project project{.folder = folder,
                    .scene = {},
                    .build = folder / std::string(k_default_build),
                    .game = folder.filename().string()};
    const std::optional<std::string> text = read_text(folder / "dream.toml");
    const core::Result<core::Config> config =
        core::Config::parse(text.value_or(std::string()));
    if (!config.has_value()) {
        return core::Error{config.error().code,
                           std::format("{}: {}", (folder / "dream.toml").string(),
                                       config.error().message)};
    }
    std::string scene_path(
        config.value().get_string("editor.scene").value_or("assets:/scenes/main.toml"));
    if (scene_path.starts_with("assets:/")) {
        scene_path = "assets/" + scene_path.substr(8);
    }
    project.scene = scene.value_or(folder / scene_path);
    if (const auto build = config.value().get_string("editor.build")) {
        project.build = folder / std::string(*build);
    }
    if (const auto game = config.value().get_string("editor.game")) {
        project.game = *game;
    }
    if (const auto folders = config.value().get_string_list("editor.assets")) {
        for (const std::string& assets : *folders) {
            project.assets.push_back((folder / assets).lexically_normal());
        }
    } else {
        project.assets.push_back(folder / "assets");
    }
    return project;
}

// Whether a ray meets a box, and how far along it.
std::optional<float> ray_hits(const runtime::CameraRay& ray, const core::Aabb& box) {
    float near = 0.0f;
    float far = std::numeric_limits<float>::max();
    const float origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const float direction[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
    const float low[3] = {box.min.x, box.min.y, box.min.z};
    const float high[3] = {box.max.x, box.max.y, box.max.z};
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(direction[axis]) < 1.0e-8f) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return std::nullopt;
            }
            continue;
        }
        float enter = (low[axis] - origin[axis]) / direction[axis];
        float leave = (high[axis] - origin[axis]) / direction[axis];
        if (enter > leave) {
            std::swap(enter, leave);
        }
        near = std::max(near, enter);
        far = std::min(far, leave);
        if (near > far) {
            return std::nullopt;
        }
    }
    return near;
}

Vec3 position_of(const runtime::World& world, runtime::Entity entity) {
    const auto* transform = world.registry().try_get<runtime::WorldTransform>(entity);
    return transform == nullptr ? Vec3{} : core::transform_point(transform->matrix, Vec3{});
}

// The boxes around an entity's model, in the world, or none for an entity without one.
std::vector<core::Aabb> boxes_of(const runtime::World& world, runtime::Entity entity) {
    std::vector<core::Aabb> boxes;
    const auto* mesh = world.registry().try_get<runtime::MeshRenderer>(entity);
    const auto* transform = world.registry().try_get<runtime::WorldTransform>(entity);
    if (mesh == nullptr || transform == nullptr || !mesh->model) {
        return boxes;
    }
    for (const runtime::ModelPart& part : mesh->model->parts) {
        if (!part.bounds.empty()) {
            boxes.push_back(core::transformed(transform->matrix, part.bounds));
        }
    }
    return boxes;
}

// A model's triangles, to find what the pointer is on.
struct PickMesh {
    struct Part {
        core::Aabb bounds;
        std::uint32_t first_index = 0;
        std::uint32_t index_count = 0;
        // Moved by a skeleton, so its triangles aren't where the file has them.
        bool skinned = false;
    };
    std::vector<Vec3> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Part> parts;
};

core::Result<runtime::AssetFinisher<PickMesh>>
prepare_pick_mesh(runtime::AssetPrepareContext& context) {
    const auto file = context.files.read(context.path);
    if (!file.has_value()) {
        return file.error();
    }
    const std::string folder(context.path.substr(0, context.path.rfind('/') + 1));
    core::Result<runtime::ModelData> model = runtime::parse_glb(
        file.value(), [&](std::string_view relative) -> core::Result<std::vector<std::byte>> {
            return context.files.read(folder + std::string(relative));
        });
    if (!model.has_value()) {
        return model.error();
    }
    auto mesh = std::make_shared<PickMesh>();
    for (const runtime::ModelVertex& vertex : model.value().vertices) {
        mesh->vertices.push_back(vertex.position);
    }
    mesh->indices.assign(model.value().indices.begin(), model.value().indices.end());
    for (const runtime::ModelPart& part : model.value().parts) {
        PickMesh::Part kept{.bounds = {},
                            .first_index = part.first_index,
                            .index_count = part.index_count,
                            .skinned = part.skin >= 0};
        for (std::uint32_t index = 0; index < part.index_count; ++index) {
            kept.bounds.add(mesh->vertices[mesh->indices[part.first_index + index]]);
        }
        mesh->parts.push_back(kept);
    }
    return runtime::AssetFinisher<PickMesh>(
        [mesh](runtime::AssetLoadContext&) -> core::Result<std::optional<PickMesh>> {
            return std::optional<PickMesh>(std::move(*mesh));
        });
}

// How far along a line a triangle is, from either side. The line's direction can have any length.
std::optional<float> triangle_hit(Vec3 origin, Vec3 direction, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab = b - a;
    const Vec3 ac = c - a;
    const Vec3 p = core::cross(direction, ac);
    const float size = core::dot(ab, p);
    if (std::abs(size) < 1.0e-12f) {
        return std::nullopt;
    }
    const Vec3 from = origin - a;
    const float u = core::dot(from, p) / size;
    const Vec3 q = core::cross(from, ab);
    const float v = core::dot(direction, q) / size;
    const float distance = core::dot(ac, q) / size;
    if (u < 0.0f || v < 0.0f || u + v > 1.0f || distance <= 0.0f) {
        return std::nullopt;
    }
    return distance;
}

class Editor final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (core::Result<void> ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        // Optional, as in games: listed, their components draw in the view too.
        if (app.has_module<particles::ParticleSystem>()) {
            if (core::Result<void> ready = m_particles.initialize(app); !ready.has_value()) {
                return ready;
            }
        }
        if (app.has_module<animation::AnimationSystem>()) {
            if (core::Result<void> ready = m_animation.initialize(app); !ready.has_value()) {
                return ready;
            }
        }
        if (core::Result<void> ready = m_overlay.initialize(app, m_renderer); !ready.has_value()) {
            return ready;
        }
        // The sky of scenes that have one worked out, which also lights their rooms as they bake.
        if (app.has_module<sky::Skies>()) {
            if (core::Result<void> ready = m_skies.initialize(app); !ready.has_value()) {
                return ready;
            }
            m_has_skies = true;
        }
        if (app.has_module<vegetation::Vegetation>()) {
            if (core::Result<void> ready = m_vegetation.initialize(app); !ready.has_value()) {
                return ready;
            }
        }
        if (app.has_module<water::Waves>()) {
            if (core::Result<void> ready = m_waters.initialize(app); !ready.has_value()) {
                return ready;
            }
        }
        if (app.has_module<light_baker::LightBaker>()) {
            if (core::Result<void> ready = m_baking.initialize(app); !ready.has_value()) {
                return ready;
            }
            m_bakes = true;
        }
        m_panels = app.create_modules<editor_panel::EditorPanel>();
        std::erase_if(m_panels, [](const auto& panel) { return panel->title().empty(); });
        if (app.has_module<editor_tool::EditorTool>()) {
            auto tool = app.create_module<editor_tool::EditorTool>();
            if (!tool.has_value()) {
                return tool.error();
            }
            m_tool = std::move(tool).value();
        }
        app.assets().register_background_loader<PickMesh>(&prepare_pick_mesh);
        // For checks that run the editor and end by themselves.
        m_quit_after_frames = app.config().get_int("editor.quit_after_frames").value_or(0);
        // A game's own components can't be built here, but they stay in the scene, editable.
        app.scenes().set_skip_unknown_components(true);
        m_scene = std::make_unique<editor::EditorScene>(app.scenes());

        m_subscriptions.push_back(app.events().subscribe<platform::PointerWheel>(
            [this](const platform::PointerWheel& wheel) { m_wheel += wheel.y; }));

        const std::span<const std::string> arguments = runtime::program_arguments();
        if (arguments.empty()) {
            m_status = "Start the editor with a project folder or a scene file: "
                       "dream_editor <folder>";
            return {};
        }
        core::Result<Project> project = find_project(arguments.front());
        if (!project.has_value()) {
            m_status = project.error().message;
            return {};
        }
        m_project = std::move(project).value();
        // The project's own assets, as its scene names them, read before the editor's: the last
        // added is read first, so later folders win, as in the game's build.
        for (const fs::path& assets : m_project->assets) {
            app.files().add_asset_folder(assets);
        }
        m_scene->set_asset_folders(m_project->assets);
        if (const core::Result<void> opened = m_scene->open(m_project->scene);
            !opened.has_value()) {
            m_status = opened.error().message;
        } else {
            m_status = std::format("Opened {}", m_project->scene.string());
            start_from_scene_camera(app);
            // For checks, which show an entity selected.
            if (const auto selected = app.config().get_string("editor.select")) {
                m_scene->select(*selected);
            }
            // For a check of Play: it plays, moves the selected entity up and saves while the
            // game runs, then quits.
            // For a check of the tools, by the pointer and the keys: see check_tools.
            m_check_tools = app.config().get_bool("editor.check_tools").value_or(false);
            if (app.config().get_bool("editor.check_play").value_or(false)) {
                m_check_play = true;
                play();
            }
        }
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        const auto seconds = static_cast<float>(time.delta_seconds);
        if (++m_frames == m_quit_after_frames) {
            app.request_quit();
        }
        if (m_check_tools) {
            check_tools(app);
        }
        // Clicks in the view and in the entity tree add to the selection while Ctrl is down.
        m_scene->set_select_adds(app.input().is_down("control"));
        m_scene->set_place_for_new(m_target);
        debug_ui::DebugUi& ui = m_overlay.begin_frame(app, seconds);
        draw_toolbar(ui, app);
        draw_panels(ui, app);
        m_overlay.end_frame();

        if (!m_overlay.wants_keyboard()) {
            shortcuts(app);
        }
        if (!m_overlay.wants_pointer()) {
            move_camera(app);
        }
        m_wheel = 0.0f;
        m_last_pointer = Vec2{app.input().pointer_position().x, app.input().pointer_position().y};

        watch_file(app, seconds);
        watch_play();
        if (m_check_play) {
            check_play(app, seconds);
        }

        keep_views();
        runtime::World* world = prepare_world();
        if (world == nullptr) {
            return;
        }
        use_pointer(app);
        // A change may have built another.
        world = prepare_world();
        if (m_has_skies) {
            m_skies.update(*world);
        }
        m_vegetation.update(*world);
        // Still, and what floats stays where the scene says, which is what gets saved.
        m_waters.update(*world, 0.0, false);
        update_baking(*world);
        if (m_particles.system() != nullptr) {
            m_particles.update(*world, time.delta_seconds);
        }
        if (m_animation.system() != nullptr) {
            m_animation.update(*world, time.delta_seconds);
        }
        draw_markers(*world);
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        if (runtime::World* world = m_scene->world()) {
            m_renderer.render(*world, commands, app.surface_size());
        } else {
            m_renderer.render(m_empty, commands, app.surface_size());
        }
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report = std::format(
            "editor frames={} entities={} problem={}{}", m_frames, m_scene->entities().size(),
            m_scene->problem().empty() ? std::string("none") : m_scene->problem(),
            m_check_report.empty() ? std::string() : " " + m_check_report);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
        // Unsaved changes aren't lost with the window: they are kept beside the scene.
        if (m_scene->is_open() && m_scene->unsaved()) {
            const fs::path backup = m_scene->file().string() + ".unsaved";
            std::ofstream out(backup, std::ios::binary | std::ios::trunc);
            const std::string text = m_scene->text();
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            out.close();
            if (out) {
                DREAM_LOG_WARNING("The scene had unsaved changes, kept in '{}'", backup.string());
            } else {
                DREAM_LOG_ERROR("The scene's unsaved changes are lost: '{}' can't be written",
                                backup.string());
            }
        }
        m_game.stop();
        m_subscriptions.clear();
    }

private:
    // The scene as the tool sees it.
    class ToolView final : public editor_tool::ToolScene {
    public:
        ToolView(Editor& editor, runtime::App& app) : m_editor(editor), m_app(app) {}

        std::vector<editor_tool::Item> selected() const override {
            std::vector<editor_tool::Item> items;
            const runtime::World& world = *m_editor.m_scene->world();
            const runtime::Registry& registry = world.registry();
            for (const std::string& name : m_editor.m_scene->selected_roots()) {
                const runtime::Entity entity = m_editor.m_scene->entity_in_world(name);
                if (entity == runtime::k_no_entity) {
                    continue;
                }
                const auto& transform = registry.get<runtime::Transform>(entity);
                editor_tool::Item item{.name = name,
                                       .position = transform.position,
                                       .rotation = transform.rotation,
                                       .scale = transform.scale,
                                       .parent = {}};
                if (const auto* parent = registry.try_get<runtime::Parent>(entity)) {
                    item.parent = registry.get<runtime::WorldTransform>(parent->entity).matrix;
                }
                items.push_back(std::move(item));
            }
            return items;
        }
        void place(std::span<const editor_tool::Item> items) override {
            std::vector<std::pair<std::string, runtime::Transform>> places;
            for (const editor_tool::Item& item : items) {
                places.emplace_back(item.name, runtime::Transform{.position = item.position,
                                                                  .rotation = item.rotation,
                                                                  .scale = item.scale});
            }
            m_editor.m_scene->place(places);
            m_editor.m_scene->world()->update_transforms();
        }
        void begin_step() override {
            m_editor.m_scene->begin_step();
        }
        void end_step() override {
            m_editor.m_scene->end_step();
        }
        core::Aabb bounds() const override {
            core::Aabb all;
            const runtime::World& world = *m_editor.m_scene->world();
            const std::set<runtime::Entity> chosen = m_editor.selected_entities();
            for (const auto [entity, mesh] :
                 world.registry().view<const runtime::MeshRenderer>().each()) {
                if (is_inside(world, entity, chosen)) {
                    for (const core::Aabb& box : boxes_of(world, entity)) {
                        all.add(box.min);
                        all.add(box.max);
                    }
                }
            }
            return all;
        }
        std::optional<editor_tool::Surface> surface(Vec3 origin, Vec3 direction) const override {
            const auto hit = m_editor.surface_under(m_app, runtime::CameraRay{origin, direction},
                                                    m_editor.selected_entities());
            return hit.has_value() ? std::optional(hit->surface) : std::nullopt;
        }
        void line(Vec3 from, Vec3 to, Vec4 color) override {
            m_editor.m_renderer.debug_lines().line(from, to, color);
        }

    private:
        Editor& m_editor;
        runtime::App& m_app;
    };

    struct SurfaceHit {
        runtime::Entity entity = runtime::k_no_entity;
        editor_tool::Surface surface;
        float distance = 0.0f;
    };

    // Whether an entity is one of these, or inside one.
    static bool is_inside(const runtime::World& world, runtime::Entity entity,
                          const std::set<runtime::Entity>& chosen) {
        while (entity != runtime::k_no_entity) {
            if (chosen.contains(entity)) {
                return true;
            }
            const auto* parent = world.registry().try_get<runtime::Parent>(entity);
            entity = parent == nullptr ? runtime::k_no_entity : parent->entity;
        }
        return false;
    }

    [[nodiscard]] std::set<runtime::Entity> selected_entities() const {
        std::set<runtime::Entity> chosen;
        for (const std::string& name : m_scene->selection()) {
            if (const runtime::Entity entity = m_scene->entity_in_world(name);
                entity != runtime::k_no_entity) {
                chosen.insert(entity);
            }
        }
        return chosen;
    }

    // The nearest triangle of a model that a line meets, leaving out those inside `without`.
    [[nodiscard]] std::optional<SurfaceHit>
    surface_under(runtime::App& app, const runtime::CameraRay& ray,
                  const std::set<runtime::Entity>& without) const {
        const runtime::World& world = *m_scene->world();
        std::optional<SurfaceHit> nearest;
        const auto consider = [&](runtime::Entity entity, float distance, Vec3 normal) {
            if (!nearest.has_value() || distance < nearest->distance) {
                // Toward where it is looked at from.
                normal = core::normalized(normal);
                nearest =
                    SurfaceHit{entity,
                               {ray.origin + ray.direction * distance,
                                core::dot(normal, ray.direction) > 0.0f ? normal * -1.0f : normal},
                               distance};
            }
        };
        for (const auto [entity, name, mesh, transform] :
             world.registry()
                 .view<const runtime::Name, const runtime::MeshRenderer,
                       const runtime::WorldTransform>()
                 .each()) {
            if (is_inside(world, entity, without)) {
                continue;
            }
            const auto setting = m_scene->setting(name.value, "mesh", "model");
            const auto* path = setting.has_value() ? std::get_if<std::string>(&*setting) : nullptr;
            const auto back = core::inverse(transform.matrix);
            if (path == nullptr || path->empty() || !back.has_value()) {
                continue;
            }
            const auto model = app.assets().load<PickMesh>(*path);
            if (!model.has_value()) {
                continue;
            }
            const PickMesh& triangles = *model.value();
            // The line in the model's own space, where one step is as far along as in the world.
            const Vec3 origin = core::transform_point(*back, ray.origin);
            const Vec3 direction = core::transform_direction(*back, ray.direction);
            for (const PickMesh::Part& part : triangles.parts) {
                const std::optional<float> box =
                    ray_hits(ray, core::transformed(transform.matrix, part.bounds));
                if (!box.has_value() || (nearest.has_value() && *box > nearest->distance)) {
                    continue;
                }
                if (part.skinned) {
                    consider(entity, *box, ray.direction * -1.0f);
                    continue;
                }
                for (std::uint32_t index = part.first_index;
                     index + 2 < part.first_index + part.index_count; index += 3) {
                    const Vec3 a = triangles.vertices[triangles.indices[index]];
                    const Vec3 b = triangles.vertices[triangles.indices[index + 1]];
                    const Vec3 c = triangles.vertices[triangles.indices[index + 2]];
                    const std::optional<float> hit = triangle_hit(origin, direction, a, b, c);
                    if (hit.has_value()) {
                        const Vec3 at = core::transform_point(transform.matrix, a);
                        consider(entity, *hit,
                                 core::cross(core::transform_point(transform.matrix, b) - at,
                                             core::transform_point(transform.matrix, c) - at));
                    }
                }
            }
        }
        return nearest;
    }

    // The world as it is now, with the editor's camera in it, or null without one.
    runtime::World* prepare_world() {
        runtime::World* world = m_scene->world();
        if (world == nullptr) {
            return nullptr;
        }
        if (m_camera_version != m_scene->world_version() || m_camera == runtime::k_no_entity) {
            add_camera(*world);
        }
        place_camera(*world);
        world->update_transforms();
        return world;
    }

    // The tool first, then selecting what is under the pointer.
    void use_pointer(runtime::App& app) {
        const Vec2 pointer{app.input().pointer_position().x, app.input().pointer_position().y};
        const platform::SurfaceSize size = app.surface_size();
        const std::optional<runtime::CameraRay> ray =
            runtime::camera_ray(*m_scene->world(), size, pointer);
        if (!ray.has_value() || size.height == 0) {
            return;
        }
        const bool pressed = app.input().was_pressed("select") && !m_overlay.wants_pointer();
        ToolView view(*this, app);
        if (m_tool != nullptr &&
            m_tool->update(
                editor_tool::Frame{.eye = ray->origin,
                                   .direction = ray->direction,
                                   .pixel = 2.0f *
                                            std::tan(core::radians(k_editor_fov_degrees) * 0.5f) /
                                            static_cast<float>(size.height),
                                   .pressed = pressed,
                                   .held = app.input().is_down("select"),
                                   .flip_snap = app.input().is_down("control")},
                view)) {
            return;
        }
        if (pressed) {
            pick(app, *ray);
        }
    }

    // Each file keeps its own view, so opening a prefab and going back finds the scene as it was.
    void keep_views() {
        if (m_scene->file() == m_viewed) {
            return;
        }
        if (!m_viewed.empty()) {
            m_views[m_viewed] = View{m_target, m_distance, m_yaw, m_pitch};
        }
        m_viewed = m_scene->file();
        if (const auto found = m_views.find(m_viewed); found != m_views.end()) {
            m_target = found->second.target;
            m_distance = found->second.distance;
            m_yaw = found->second.yaw;
            m_pitch = found->second.pitch;
        } else if (m_scene->can_go_back()) {
            // A prefab is around the middle.
            m_target = {};
            m_distance = 5.0f;
        }
    }

    // A key of the editor's own project file. An editor whose file is older may not have it.
    static bool pressed(const runtime::App& app, const std::string& action) {
        return app.config().contains("input.actions." + action) && app.input().was_pressed(action);
    }

    void draw_toolbar(debug_ui::DebugUi& ui, runtime::App& app) {
        const auto width = static_cast<float>(app.surface_size().width);
        ui.next_window_placement(Vec2{k_margin, k_margin},
                                 Vec2{std::max(width - 2.0f * k_margin, 200.0f), k_toolbar_height});
        if (ui.begin_window("Scene")) {
            const std::string name =
                m_scene->is_open() ? m_scene->file().filename().string() : std::string("No scene");
            ui.text(std::format("{}{}", name, m_scene->unsaved() ? " (unsaved)" : ""));
            if (m_scene->is_open()) {
                ui.same_line();
                if (ui.button("Save")) {
                    save();
                }
                ui.tooltip("Ctrl+S");
                ui.same_line();
                if (ui.button("Undo") && m_scene->can_undo()) {
                    m_scene->undo();
                }
                ui.tooltip("Ctrl+Z");
                ui.same_line();
                if (ui.button("Redo") && m_scene->can_redo()) {
                    m_scene->redo();
                }
                ui.tooltip("Ctrl+Y");
                ui.same_line();
                if (ui.button("Revert")) {
                    revert();
                }
                ui.tooltip("Reads the scene file again, dropping unsaved changes");
                ui.same_line();
                draw_play(ui);
                draw_baking(ui);
                if (m_scene->can_go_back()) {
                    ui.same_line();
                    if (ui.button("Back")) {
                        if (const core::Result<void> back = m_scene->go_back(); !back.has_value()) {
                            m_status = back.error().message;
                        } else {
                            m_status = std::format("Opened {}", m_scene->file().string());
                        }
                    }
                    ui.tooltip("Goes back to the scene this prefab was opened from");
                }
                if (m_tool != nullptr) {
                    m_tool->draw_options(ui);
                }
            }
            ui.text_disabled(m_status);
            // Shown here too, as with nothing selected the inspector doesn't say it.
            if (const std::string problem = m_scene->problem(); !problem.empty()) {
                ui.text(std::format("The scene can't be shown as it is: {}", problem));
            }
        }
        ui.end_window();
    }

    // "Bake light", for a scene with a room that has a baked_light (ADR 0187).
    void draw_baking(debug_ui::DebugUi& ui) {
        runtime::World* const world = m_scene->world();
        if (!m_bakes || !m_project.has_value() || world == nullptr ||
            world->registry().view<const runtime::BakedLight>().empty()) {
            return;
        }
        ui.same_line();
        if (m_baking.busy()) {
            if (ui.button("Stop baking")) {
                m_baking.stop();
                m_status = "Stopped baking the light";
            } else {
                m_status = std::format("Baking the light: {:.0f}%", m_baking.progress() * 100.0f);
            }
        } else if (ui.button("Bake light")) {
            const core::Result<void> started = m_baking.start(*world);
            m_status = started.has_value() ? "Baking the light" : started.error().message;
        }
        ui.tooltip("Works out the light of the rooms with a baked_light, and writes their files");
    }

    void update_baking(runtime::World& world) {
        const bool baking = m_baking.busy();
        if (!m_baking.update(world)) {
            if (baking && !m_baking.busy()) {
                m_status = "The light couldn't be baked: see the log";
            }
            return;
        }
        // Into the project's folder that has the scene, or its first one.
        fs::path folder = m_project->assets.empty() ? fs::path() : m_project->assets.front();
        for (const fs::path& assets : m_project->assets) {
            const fs::path within = m_scene->file().lexically_relative(assets);
            if (!within.empty() && *within.begin() != "..") {
                folder = assets;
            }
        }
        const core::Result<std::size_t> saved = m_baking.save(folder);
        m_status = saved.has_value() ? std::format("Baked the light of {} rooms into {}",
                                                   saved.value(), folder.string())
                                     : saved.error().message;
    }

    void draw_play(debug_ui::DebugUi& ui) {
        if (!m_project.has_value()) {
            return;
        }
        if (m_play == Play::Idle) {
            if (ui.button("Play")) {
                play();
            }
            ui.tooltip(std::format("Saves, builds {} in {}, and starts it", m_project->game,
                                   m_project->build.string()));
        } else if (ui.button("Stop")) {
            m_game.stop();
            m_play = Play::Idle;
            m_status = "Stopped";
        }
    }

    void draw_panels(debug_ui::DebugUi& ui, runtime::App& app) {
        const auto width = static_cast<float>(app.surface_size().width);
        const auto height = static_cast<float>(app.surface_size().height);
        const float top = k_toolbar_height + 2.0f * k_margin;
        std::size_t left_count = 0;
        std::size_t right_count = 0;
        for (const auto& panel : m_panels) {
            (panel->side() == editor_panel::EditorPanel::Side::Left ? left_count : right_count)++;
        }
        std::size_t left = 0;
        std::size_t right = 0;
        for (const auto& panel : m_panels) {
            const bool on_left = panel->side() == editor_panel::EditorPanel::Side::Left;
            const std::size_t count = on_left ? left_count : right_count;
            std::size_t& index = on_left ? left : right;
            const float each = (height - top - k_margin) / static_cast<float>(count);
            ui.next_window_placement(
                Vec2{on_left ? k_margin : width - k_panel_width - k_margin,
                     top + each * static_cast<float>(index)},
                Vec2{k_panel_width, each - k_margin});
            ++index;
            if (ui.begin_window(panel->title()) && m_scene->is_open()) {
                panel->draw(ui, *m_scene);
            }
            ui.end_window();
        }
    }

    void shortcuts(runtime::App& app) {
        const runtime::InputActions& input = app.input();
        const bool control = input.is_down("control");
        if (control && input.was_pressed("save")) {
            save();
        } else if (control && input.was_pressed("undo") && m_scene->can_undo()) {
            m_scene->undo();
        } else if (control && input.was_pressed("redo") && m_scene->can_redo()) {
            m_scene->redo();
        } else if (control && pressed(app, "copy")) {
            m_scene->copy_selected();
        } else if (control && pressed(app, "paste")) {
            m_scene->paste();
        } else if (control && pressed(app, "duplicate")) {
            m_scene->duplicate_selected();
        } else if (input.was_pressed("delete") && !m_scene->selected().empty()) {
            m_scene->remove_selected();
        } else if (input.was_pressed("focus")) {
            focus_selected();
        } else if (!control && m_tool != nullptr && m_scene->world() != nullptr) {
            ToolView view(*this, app);
            for (const char* const command :
                 {"move", "turn", "scale", "own_axes", "snap", "drop", "cancel"}) {
                if (pressed(app, std::string("tool_") + command)) {
                    static_cast<void>(m_tool->command(command, view));
                }
            }
        }
    }

    void save() {
        if (const core::Result<void> saved = m_scene->save(); !saved.has_value()) {
            m_status = saved.error().message;
            return;
        }
        m_status = std::format("Saved {}", m_scene->file().string());
        // A running game picks the change up when its assets are built again.
        if (m_play == Play::Running) {
            m_restage = true;
        }
    }

    void revert() {
        if (const core::Result<void> reverted = m_scene->reload(); !reverted.has_value()) {
            m_status = reverted.error().message;
        } else {
            m_status = "Read the scene file again";
        }
    }

    // Another program, such as a text editor or git, changed the file: it is read again, unless
    // there are changes here, which win until saved or reverted.
    void watch_file(runtime::App& app, float seconds) {
        m_file_check -= seconds;
        if (m_file_check > 0.0f || !m_scene->is_open()) {
            return;
        }
        m_file_check = 1.0f;
        if (m_scene->changed_on_disk()) {
            if (m_scene->unsaved()) {
                m_status = "The file changed on disk; Save keeps these changes, Revert takes those";
            } else {
                revert();
            }
        }
        // The prefabs it uses may change too.
        std::map<std::string, std::int64_t> versions;
        for (const std::string& prefab : m_scene->used_prefabs()) {
            versions[prefab] = app.files().version(prefab).value_or(0);
        }
        const bool changed = std::ranges::any_of(versions, [this](const auto& prefab) {
            const auto before = m_prefab_versions.find(prefab.first);
            return before != m_prefab_versions.end() && before->second != prefab.second;
        });
        m_prefab_versions = std::move(versions);
        if (changed) {
            m_scene->refresh();
        }
    }

    void play() {
        if (m_scene->unsaved()) {
            save();
        }
        const fs::path log = m_project->build / "editor_play.log";
        if (!m_build.run("cmake", {"--build", m_project->build.string(), "--target", m_project->game},
                         m_project->folder, log)) {
            m_status = std::format("CMake can't be started to build {}: is it on the PATH?",
                                   m_project->game);
            return;
        }
        m_play = Play::Building;
        m_status = std::format("Building {}...", m_project->game);
    }

    // The game's program: in <build>/<game>/ for a game in its own repository, or deeper, as the
    // engine's samples are in <build>/samples/<sample>/<game>/.
    [[nodiscard]] fs::path find_program() const {
        const std::string file = m_project->game + std::string(k_program_suffix);
        const fs::path usual = m_project->build / m_project->game / file;
        std::error_code error;
        if (fs::exists(usual, error)) {
            return usual;
        }
        for (fs::recursive_directory_iterator it(m_project->build, error), end;
             !error && it != end; it.increment(error)) {
            if (it.depth() > 4) {
                it.disable_recursion_pending();
                continue;
            }
            if (it->path().filename() == file &&
                it->path().parent_path().filename() == m_project->game) {
                return it->path();
            }
        }
        return usual;
    }

    void watch_play() {
        if (m_play == Play::Building && !m_build.running()) {
            if (m_build.exit_code() != 0) {
                m_play = Play::Idle;
                m_status = std::format("The build failed; see {}",
                                       (m_project->build / "editor_play.log").string());
                return;
            }
            const fs::path program = find_program();
            const fs::path folder = program.parent_path();
            // What the game prints goes beside the build, to read when it misbehaves.
            if (!m_game.start(program, folder, m_project->build / "editor_game.log")) {
                m_play = Play::Idle;
                m_status = std::format("{} can't be started", program.string());
                return;
            }
            m_play = Play::Running;
            m_status = std::format("{} is running: saved changes reach it as it runs; its "
                                   "output is in {}",
                                   m_project->game,
                                   (m_project->build / "editor_game.log").string());
        } else if (m_play == Play::Running) {
            if (!m_game.running()) {
                m_play = Play::Idle;
                m_status = std::format("{} ended", m_project->game);
            } else if (m_restage && !m_build.running()) {
                m_restage = false;
                static_cast<void>(m_build.run(
                    "cmake",
                    {"--build", m_project->build.string(), "--target", m_project->game + "_assets"},
                    m_project->folder, m_project->build / "editor_assets.log"));
            }
        }
    }

    // The steps of the Play check, a few seconds apart, so the game has time to start and to
    // reload.
    void check_play(runtime::App& app, float seconds) {
        m_check_time += seconds;
        if (m_play == Play::Idle || m_check_time > 900.0f) {
            m_check_report =
                m_check_saved ? "play: ended after saving" : "play: ended before saving";
            app.request_quit();
            m_check_play = false;
            return;
        }
        if (m_play != Play::Running) {
            m_check_time = 0.0f;
            return;
        }
        if (!m_check_saved && m_check_time > 4.0f) {
            const std::string entity = m_scene->selected();
            m_scene->set_setting(entity, "transform", "position",
                                 std::vector<double>{0.0, 2.5, 0.0});
            save();
            m_check_saved = true;
            m_check_time = 0.0f;
        } else if (m_check_saved && !m_restage && !m_build.running() && m_check_time > 6.0f) {
            m_check_report =
                std::format("play: saved while running, assets build exit={}", m_build.exit_code());
            app.request_quit();
            m_check_play = false;
        }
    }

    // What a person does with the pointer and the keys to the template's crate: click it, drag it a
    // meter along X, copy it, lift the copy and drop it on the crate, and undo that. Nothing is
    // saved.
    void check_tools(runtime::App& app) {
        runtime::World* world = m_scene->world();
        const std::int64_t step = m_frames - 3;
        if (world == nullptr || step < 0) {
            return;
        }
        const auto place = [&](std::string_view name) {
            const runtime::Entity entity = m_scene->entity_in_world(name);
            // Undoing builds another world.
            return entity == runtime::k_no_entity ? Vec3{} : position_of(*m_scene->world(), entity);
        };
        // As the App hands them on.
        const auto send = [&](const auto& event) {
            app.input().apply(event);
            app.events().publish(event);
        };
        const auto point = [&](Vec3 at) {
            const platform::SurfaceSize size = app.surface_size();
            const auto camera = runtime::camera_view(*world, size);
            if (!camera.has_value()) {
                return;
            }
            const Vec4 on_screen = camera->view_projection * Vec4{at.x, at.y, at.z, 1.0f};
            send(platform::PointerMoved{
                .x = (on_screen.x / on_screen.w * 0.5f + 0.5f) * static_cast<float>(size.width),
                .y = (0.5f - on_screen.y / on_screen.w * 0.5f) * static_cast<float>(size.height)});
        };
        const auto button = [&](bool down) {
            send(platform::PointerButtonChanged{platform::PointerButton::Left, down});
        };
        const auto key = [&](platform::Key which, bool down) {
            send(platform::KeyChanged{which, down});
        };
        // On the red arrow of what is at `at`: the handles are 110 pixels long.
        const auto arrow = [&](Vec3 at, Vec3 axis) {
            const float pixel = 2.0f * std::tan(core::radians(k_editor_fov_degrees) * 0.5f) /
                                static_cast<float>(app.surface_size().height);
            const Vec3 eye = position_of(*world, m_camera);
            return at + axis * (core::length(at - eye) * pixel * 110.0f * 0.6f);
        };
        const Vec3 x{1.0f, 0.0f, 0.0f};
        const Vec3 y{0.0f, 1.0f, 0.0f};
        switch (step) {
        case 0:
            point(place("crate") - Vec3{0.0f, 0.4f, 0.0f});
            button(true);
            break;
        case 1:
            button(false);
            m_check_report = std::format("tools: selected={}", m_scene->selected());
            break;
        case 2:
            m_check_from = place("crate");
            point(arrow(m_check_from, x));
            button(true);
            break;
        case 3:
            point(arrow(m_check_from, x) + x);
            break;
        case 4:
            button(false);
            m_check_report += std::format(" moved={:.2f}", place("crate").x - m_check_from.x);
            key(platform::Key::LeftControl, true);
            key(platform::Key::D, true);
            break;
        case 5:
            key(platform::Key::D, false);
            key(platform::Key::LeftControl, false);
            m_check_report += std::format(" copy={}", m_scene->selected());
            m_check_from = place("crate_2");
            point(arrow(m_check_from, y));
            button(true);
            break;
        case 6:
            point(arrow(m_check_from, y) + y * 3.0f);
            break;
        case 7:
            button(false);
            m_check_report += std::format(" lifted={:.2f}", place("crate_2").y - m_check_from.y);
            break;
        case 8:
            key(platform::Key::End, true);
            break;
        case 9:
            key(platform::Key::End, false);
            m_check_report += std::format(" dropped={:.2f}", place("crate_2").y - place("crate").y);
            m_scene->undo();
            m_scene->undo();
            m_scene->undo();
            m_check_report += std::format(" undone={:.2f}", place("crate").x);
            revert();
            break;
        default:
            break;
        }
    }

    // The editor's camera starts where the scene's own looks from, when it has one.
    void start_from_scene_camera(runtime::App& app) {
        runtime::World* world = m_scene->world();
        if (world == nullptr) {
            return;
        }
        const runtime::Entity camera = runtime::active_camera(*world);
        if (camera == runtime::k_no_entity) {
            return;
        }
        const Vec3 eye = position_of(*world, camera);
        const auto& lens = world->registry().get<runtime::Camera>(camera);
        m_target = lens.target.value_or(eye + Vec3{0.0f, 0.0f, -5.0f});
        const Vec3 offset = eye - m_target;
        m_distance = std::max(core::length(offset), 0.5f);
        m_yaw = std::atan2(offset.x, offset.z);
        m_pitch = std::asin(std::clamp(offset.y / m_distance, -1.0f, 1.0f));
        static_cast<void>(app);
    }

    void add_camera(runtime::World& world) {
        m_camera = world.create_entity();
        world.registry().emplace<runtime::Camera>(
            m_camera, runtime::Camera{.vertical_fov_degrees = k_editor_fov_degrees,
                                      .z_near = 0.05f,
                                      .z_far = 1000.0f,
                                      .target = m_target,
                                      .priority = k_editor_camera_priority});
        // A scene without a light, as a prefab often is, would be black.
        const runtime::Registry& registry = world.registry();
        if (registry.view<const runtime::DirectionalLight>().empty() &&
            registry.view<const runtime::PointLight>().empty() &&
            registry.view<const runtime::SpotLight>().empty()) {
            world.registry().emplace<runtime::DirectionalLight>(m_camera);
        }
        m_camera_version = m_scene->world_version();
    }

    void place_camera(runtime::World& world) {
        const Vec3 offset{std::cos(m_pitch) * std::sin(m_yaw), std::sin(m_pitch),
                          std::cos(m_pitch) * std::cos(m_yaw)};
        world.registry().get<runtime::Transform>(m_camera).position = m_target + offset * m_distance;
        world.registry().get<runtime::Camera>(m_camera).target = m_target;
    }

    // Right drag turns around the target, middle drag moves it, and the wheel goes nearer.
    void move_camera(runtime::App& app) {
        const Vec2 pointer{app.input().pointer_position().x, app.input().pointer_position().y};
        const Vec2 moved = pointer - m_last_pointer;
        if (app.input().is_down("orbit")) {
            m_yaw -= moved.x * 0.008f;
            m_pitch = std::clamp(m_pitch + moved.y * 0.008f, -1.5f, 1.5f);
        }
        if (app.input().is_down("pan")) {
            const Vec3 forward{-std::cos(m_pitch) * std::sin(m_yaw), -std::sin(m_pitch),
                               -std::cos(m_pitch) * std::cos(m_yaw)};
            const Vec3 right = core::normalized(core::cross(forward, Vec3{0.0f, 1.0f, 0.0f}));
            const Vec3 up = core::cross(right, forward);
            const float scale = m_distance * 0.0015f;
            m_target = m_target - right * (moved.x * scale) + up * (moved.y * scale);
        }
        if (m_wheel != 0.0f) {
            m_distance = std::clamp(m_distance * std::pow(0.88f, m_wheel), 0.2f, 2000.0f);
        }
    }

    // Selects what is under the pointer: the nearest model, or the marker of an entity without
    // one, such as a light.
    void pick(runtime::App& app, const runtime::CameraRay& ray) {
        const runtime::World& world = *m_scene->world();
        std::string nearest;
        float nearest_distance = std::numeric_limits<float>::max();
        if (const auto hit = surface_under(app, ray, {})) {
            nearest = world.registry().get<runtime::Name>(hit->entity).value;
            nearest_distance = hit->distance;
        }
        for (const auto [entity, name] : world.registry().view<const runtime::Name>().each()) {
            if (!boxes_of(world, entity).empty()) {
                continue;
            }
            const Vec3 at = position_of(world, entity);
            const core::Aabb box{at - Vec3{0.25f, 0.25f, 0.25f}, at + Vec3{0.25f, 0.25f, 0.25f}};
            // Not one the view is inside of, as it starts in the scene's own camera's.
            if (const std::optional<float> hit = ray_hits(ray, box);
                hit.has_value() && *hit > 0.0f && *hit < nearest_distance) {
                nearest_distance = *hit;
                nearest = name.value;
            }
        }
        m_scene->select(whole_or_part(nearest));
    }

    // A prefab's copy is selected whole first. A click on one that already is selects the part.
    [[nodiscard]] std::string whole_or_part(const std::string& entity) const {
        if (!editor_panel::in_prefab(entity)) {
            return entity;
        }
        const std::string copy = entity.substr(0, entity.find('/'));
        const std::vector<std::string> selection = m_scene->selection();
        const bool chosen = selection.size() == 1 && (selection.front() == copy ||
                                                      selection.front().starts_with(copy + "/"));
        return chosen ? entity : copy;
    }

    void focus_selected() {
        runtime::World* world = m_scene->world();
        const runtime::Entity entity =
            world == nullptr ? runtime::k_no_entity : m_scene->entity_in_world(m_scene->selected());
        if (entity == runtime::k_no_entity) {
            return;
        }
        // With what is inside it, such as a prefab's.
        core::Aabb all;
        for (const auto [other, mesh] :
             world->registry().view<const runtime::MeshRenderer>().each()) {
            if (is_inside(*world, other, {entity})) {
                for (const core::Aabb& box : boxes_of(*world, other)) {
                    all.add(box.min);
                    all.add(box.max);
                }
            }
        }
        if (all.empty()) {
            m_target = position_of(*world, entity);
            m_distance = 4.0f;
        } else {
            m_target = (all.min + all.max) * 0.5f;
            m_distance = std::max(core::length(all.max - all.min) * 1.5f, 1.0f);
        }
    }

    // Small crosses where entities without a model are, such as lights, and boxes around the
    // selected one.
    void draw_markers(const runtime::World& world) {
        runtime::DebugLines& lines = m_renderer.debug_lines();
        const std::set<runtime::Entity> selected = selected_entities();
        for (const auto [entity, name] : world.registry().view<const runtime::Name>().each()) {
            const std::vector<core::Aabb> boxes = boxes_of(world, entity);
            const auto* const room = world.registry().try_get<runtime::BakedLight>(entity);
            const auto* const at = world.registry().try_get<runtime::WorldTransform>(entity);
            if (room != nullptr && at != nullptr) {
                lines.box(position_of(world, entity), core::rotation_of(at->matrix),
                          room->size * 0.5f, Vec4{0.9f, 0.6f, 1.0f, 1.0f});
            }
            const bool is_selected = is_inside(world, entity, selected);
            const Vec4 color = is_selected ? Vec4{1.0f, 0.75f, 0.1f, 1.0f}
                                           : Vec4{0.6f, 0.8f, 1.0f, 1.0f};
            if (boxes.empty()) {
                lines.cross(position_of(world, entity), is_selected ? 0.5f : 0.3f, color);
            } else if (is_selected) {
                for (const core::Aabb& box : boxes) {
                    lines.box((box.min + box.max) * 0.5f, core::Quat{}, (box.max - box.min) * 0.5f,
                              color);
                }
            }
        }
    }

    struct View {
        Vec3 target;
        float distance = 10.0f;
        float yaw = 0.0f;
        float pitch = 0.5f;
    };

    enum class Play { Idle, Building, Running };

    runtime::Renderer m_renderer;
    runtime::Particles m_particles;
    runtime::Animation m_animation;
    // Only where the configuration lists their modules.
    runtime::Skies m_skies;
    runtime::Vegetation m_vegetation;
    runtime::Waters m_waters;
    runtime::LightBaking m_baking;
    bool m_has_skies = false;
    bool m_bakes = false;
    runtime::DebugOverlay m_overlay;
    std::vector<std::unique_ptr<editor_panel::EditorPanel>> m_panels;
    // Null without an editor_tool in the configuration.
    std::unique_ptr<editor_tool::EditorTool> m_tool;
    std::unique_ptr<editor::EditorScene> m_scene;
    fs::path m_viewed;
    std::map<fs::path, View> m_views;
    std::map<std::string, std::int64_t> m_prefab_versions;
    std::optional<Project> m_project;
    std::vector<runtime::Subscription> m_subscriptions;
    runtime::World m_empty;
    std::string m_status;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;

    runtime::Entity m_camera = runtime::k_no_entity;
    std::uint64_t m_camera_version = 0;
    Vec3 m_target;
    float m_distance = 10.0f;
    float m_yaw = 0.0f;
    float m_pitch = 0.5f;
    float m_wheel = 0.0f;
    Vec2 m_last_pointer;
    float m_file_check = 1.0f;

    editor::Process m_build;
    editor::Process m_game;
    Play m_play = Play::Idle;
    bool m_restage = false;
    bool m_check_play = false;
    bool m_check_tools = false;
    Vec3 m_check_from;
    bool m_check_saved = false;
    float m_check_time = 0.0f;
    std::string m_check_report;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Editor>();
}
