#pragma once

#include "dream/editor_panel/editor_panel.h"
#include "dream/runtime/scene_document.h"
#include "dream/runtime/scene_loader.h"
#include "dream/runtime/world.h"

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::editor {

// The scene being edited (ADR 0046): its file's text as a SceneDocument, which panels change
// through SceneModel, and the world built from it for the scene view. Each change builds the world
// again; one the scene loader refuses keeps the change, shows the problem, and keeps the last world
// that built, so the next change can fix it.
//
// Moving, turning or scaling an entity changes the world in place, as building it for every step of
// a drag would be slow (ADR 0176).
class EditorScene final : public editor_panel::SceneModel {
public:
    explicit EditorScene(runtime::SceneLoader& loader) : m_loader(loader) {}

    // Reads the scene file on disk. Fails when it can't be read or isn't TOML.
    [[nodiscard]] core::Result<void> open(std::filesystem::path file);
    // Writes it back, and remembers that it is saved.
    [[nodiscard]] core::Result<void> save();
    // Reads it again from disk, as when another program changed it, dropping unsaved changes.
    [[nodiscard]] core::Result<void> reload();

    [[nodiscard]] const std::filesystem::path& file() const noexcept {
        return m_file;
    }
    [[nodiscard]] bool is_open() const noexcept {
        return !m_file.empty();
    }
    [[nodiscard]] bool unsaved() const noexcept {
        return m_unsaved;
    }
    // The scene as it is now, as save would write it.
    [[nodiscard]] std::string text() const {
        return m_document.to_toml();
    }
    // The files of the project's assets: "assets:/" paths, later folders first. New prefabs go in
    // the first folder.
    void set_asset_folders(std::vector<std::filesystem::path> folders) {
        m_asset_folders = std::move(folders);
        m_prefabs_found.reset();
    }
    // The prefabs the scene uses, directly or through others.
    [[nodiscard]] const std::vector<std::string>& used_prefabs() const noexcept {
        return m_used_prefabs;
    }
    // Builds the world again, as when a prefab's file changed.
    void refresh() {
        rebuild();
    }

    // Whether a scene was left for the prefab that is open, and going back to it. Fails with
    // unsaved changes.
    [[nodiscard]] bool can_go_back() const noexcept {
        return !m_came_from.empty();
    }
    [[nodiscard]] core::Result<void> go_back();

    // Whether the file on disk since it was opened or saved here.
    [[nodiscard]] bool changed_on_disk() const;

    // Changes in a row, such as dragging a value, undo as one.
    void undo();
    void redo();
    [[nodiscard]] bool can_undo() const noexcept {
        return !m_undo.empty();
    }
    [[nodiscard]] bool can_redo() const noexcept {
        return !m_redo.empty();
    }

    // Every change until end_step undoes as one, however long it takes, such as a drag.
    void begin_step();
    void end_step();

    // Puts entities at these places, relative to their parents. What a place has as the scene
    // does isn't written.
    void place(std::span<const std::pair<std::string, runtime::Transform>> places);

    // Copies the selected entities, with those inside them, to paste as often as wanted, also in
    // another scene. They keep the names of others they had; among themselves, the copies name
    // each other.
    void copy_selected();
    void paste();

    // While on, select adds to the selection, or takes away one that is in it.
    void set_select_adds(bool adds) noexcept {
        m_select_adds = adds;
    }
    // The selected ones that aren't inside another that is.
    [[nodiscard]] std::vector<std::string> selected_roots() const;

    // Where add_prefab puts them.
    void set_place_for_new(core::Vec3 position) noexcept {
        m_place_for_new = position;
    }

    // Null until a scene has built.
    [[nodiscard]] runtime::World* world() noexcept {
        return m_world.get();
    }
    // Rises each time the world is built again, so the view can put its camera back in.
    [[nodiscard]] std::uint64_t world_version() const noexcept {
        return m_world_version;
    }
    // The entity in the world that has the scene's entity's name.
    [[nodiscard]] runtime::Entity entity_in_world(std::string_view name) const;

    // SceneModel.
    std::vector<std::string> entities() const override;
    std::string parent(std::string_view entity) const override;
    std::vector<std::string> components(std::string_view entity) const override;
    std::vector<std::string> settings(std::string_view entity,
                                      std::string_view component) const override;
    std::optional<core::ConfigValue> setting(std::string_view entity, std::string_view component,
                                             std::string_view key) const override;
    void set_setting(std::string_view entity, std::string_view component, std::string_view key,
                     core::ConfigValue value) override;
    void remove_setting(std::string_view entity, std::string_view component,
                        std::string_view key) override;
    void add_component(std::string_view entity, std::string_view component) override;
    void remove_component(std::string_view entity, std::string_view component) override;
    std::string add_entity(std::string_view name) override;
    void remove_entity(std::string_view entity) override;
    core::Result<void> rename_entity(std::string_view from, std::string_view to) override;
    core::Result<void> set_parent(std::string_view entity, std::string_view parent) override;
    std::vector<core::ComponentInfo> component_types() const override;
    const core::ComponentInfo* component_type(std::string_view component) const override;
    std::string selected() const override {
        return m_selected.empty() ? std::string() : m_selected.back();
    }
    std::vector<std::string> selection() const override {
        return m_selected;
    }
    void duplicate_selected() override;
    void remove_selected() override;
    std::vector<std::string> prefabs() const override;
    std::string prefab(std::string_view entity) const override;
    bool overridden(std::string_view entity, std::string_view component,
                    std::string_view key) const override;
    core::Result<void> add_prefab(std::string_view path) override;
    core::Result<void> make_prefab(std::string_view name) override;
    core::Result<void> edit_prefab(std::string_view path) override;
    void select(std::string_view entity) override;
    std::string problem() const override {
        return m_problem;
    }

private:
    // Copied entities, by name, with the others among them that each component names.
    struct Copied {
        std::vector<std::pair<std::string, runtime::SceneTable>> entities;
        runtime::SceneReferences references;
    };

    [[nodiscard]] bool exists(std::string_view entity) const;
    // The table that holds a component's settings: for a prefab's entity, its overrides. Null
    // without one.
    [[nodiscard]] const runtime::SceneTable* held(std::string_view entity,
                                                  std::string_view component) const;
    // The same, added when there is none. Null for an entity the scene doesn't have.
    runtime::SceneTable* add_held(std::string_view entity, std::string_view component);
    // Changes a part of an entity's place, in the scene and in the world as it is. Returns whether
    // the world must be built again for it.
    bool set_place(std::string_view entity, std::string_view key, const core::ConfigValue& value);
    // The entities and all those inside them, in the scene file's order.
    [[nodiscard]] std::vector<std::string> with_inside(std::vector<std::string> entities) const;
    [[nodiscard]] Copied copy(const std::vector<std::string>& roots) const;
    void add_copies(const Copied& copied);
    [[nodiscard]] std::string new_name(std::string_view like) const;
    // The virtual path of the open file, or empty when it isn't among the assets.
    [[nodiscard]] std::string own_path() const;
    void forget_gone();

    // Before a change: remembers the document to undo to, unless the last change was a moment
    // ago, so a drag undoes as one.
    void before_change();
    // After a change: builds the world again.
    void after_change();
    void rebuild();

    runtime::SceneLoader& m_loader;
    std::filesystem::path m_file;
    std::filesystem::file_time_type m_file_time{};
    runtime::SceneDocument m_document;
    std::vector<runtime::SceneDocument> m_undo;
    std::vector<runtime::SceneDocument> m_redo;
    std::chrono::steady_clock::time_point m_last_change{};
    std::unique_ptr<runtime::World> m_world;
    std::uint64_t m_world_version = 0;
    // The scene with its prefabs in place, as the world was last built from.
    core::Config m_whole;
    std::vector<std::string> m_used_prefabs;
    // The prefabs' entities, by the copy they are in.
    std::map<std::string, std::vector<std::string>, std::less<>> m_parts;
    runtime::SceneReferences m_references;
    std::vector<std::string> m_selected;
    bool m_select_adds = false;
    Copied m_copied;
    core::Vec3 m_place_for_new;
    std::vector<std::filesystem::path> m_asset_folders;
    std::vector<std::filesystem::path> m_came_from;
    // Panels ask each frame, so the folders are looked through once a second.
    mutable std::vector<std::string> m_prefabs;
    mutable std::optional<std::chrono::steady_clock::time_point> m_prefabs_found;
    // Between begin_step and end_step, and whether something changed since.
    bool m_in_step = false;
    bool m_step_changed = false;
    std::string m_problem;
    bool m_unsaved = false;
};

} // namespace dream::editor
