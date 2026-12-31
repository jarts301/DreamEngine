#include "editor_scene.h"

#include "dream/core/log.h"
#include "dream/runtime/prefab.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>
#include <utility>

namespace dream::editor {
namespace {

using runtime::SceneTable;

// A dotted key's table and last part: "clips.walk.fps" is "fps" in the table clips.walk.
std::pair<std::vector<std::string>, std::string> split_key(std::string_view key) {
    std::vector<std::string> tables;
    std::size_t start = 0;
    for (std::size_t dot = key.find('.'); dot != std::string_view::npos;
         dot = key.find('.', start)) {
        tables.emplace_back(key.substr(start, dot - start));
        start = dot + 1;
    }
    return {std::move(tables), std::string(key.substr(start))};
}

const SceneTable* find_table(const SceneTable* table, const std::vector<std::string>& path) {
    for (const std::string& part : path) {
        if (table == nullptr) {
            return nullptr;
        }
        table = table->table(part);
    }
    return table;
}

void collect_settings(const SceneTable& table, const std::string& prefix,
                      std::vector<std::string>& keys) {
    for (const auto& [key, value] : table.values()) {
        keys.push_back(prefix + key);
    }
    for (const auto& [name, child] : table.tables()) {
        collect_settings(child, prefix + name + ".", keys);
    }
}

// The copy that a prefab's entity is in, as the scene names it, and what the prefab calls it.
std::pair<std::string_view, std::string_view> split_part(std::string_view entity) {
    const std::size_t end = entity.find(runtime::k_prefab_separator);
    return end == std::string_view::npos ? std::pair{entity, std::string_view{}}
                                         : std::pair{entity.substr(0, end), entity.substr(end + 1)};
}

core::Error scene_error(std::string message) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
}

// Rounded as a person would type it, without a -0.
core::ConfigValue list_of(core::Vec3 vector, double places) {
    std::vector<double> list;
    for (const float value : {vector.x, vector.y, vector.z}) {
        list.push_back(std::round(static_cast<double>(value) * places) / places + 0.0);
    }
    return list;
}

core::Vec3 vec3_of(const core::ConfigValue* value, core::Vec3 fallback) {
    const auto* list = value == nullptr ? nullptr : std::get_if<std::vector<double>>(value);
    if (list == nullptr || list->size() != 3) {
        return fallback;
    }
    return {static_cast<float>((*list)[0]), static_cast<float>((*list)[1]),
            static_cast<float>((*list)[2])};
}

// The name after its entity, or the copy it is part of, has a new one.
std::string renamed_as(std::string_view name, const std::map<std::string, std::string>& renamed) {
    const std::string_view outer = split_part(name).first;
    const auto found = renamed.find(std::string(outer));
    return found == renamed.end() ? std::string(name)
                                  : found->second + std::string(name.substr(outer.size()));
}

// A component's settings in an entity's table, or in what a copy changes in its `part`. Null when
// there are none.
SceneTable* component_in(SceneTable* entity, std::string_view part, std::string_view component) {
    if (entity != nullptr && !part.empty()) {
        entity = entity->table("overrides");
        entity = entity == nullptr ? nullptr : entity->table(part);
    }
    return entity == nullptr ? nullptr : entity->table(component);
}

// Puts new names in place of the old in a component's settings, where they name an entity.
void rename_in(SceneTable& table, const std::vector<std::string>& named,
               const std::map<std::string, std::string>& renamed) {
    const std::vector<SceneTable::Value> values = table.values();
    for (const auto& [key, value] : values) {
        const auto* text = std::get_if<std::string>(&value);
        if (text == nullptr || std::ranges::find(named, *text) == named.end()) {
            continue;
        }
        if (std::string name = renamed_as(*text, renamed); name != *text) {
            table.set(key, std::move(name));
        }
    }
    const std::vector<SceneTable::Table> tables = table.tables();
    for (const auto& [name, inside] : tables) {
        rename_in(*table.table(name), named, renamed);
    }
}

core::Result<void> write_file(const std::filesystem::path& file, const std::string& text) {
    // Written beside it first, then moved over it, so a failed write leaves the old file whole.
    const std::filesystem::path temporary = file.string() + ".saving";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        // What a full disk has no room for may fail only here.
        out.close();
        if (!out) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return core::Error{core::ErrorCode::IoError,
                               std::format("'{}' can't be written", temporary.string())};
        }
    }
    std::error_code error;
    std::filesystem::rename(temporary, file, error);
    if (error) {
        std::filesystem::remove(temporary, error);
        return core::Error{core::ErrorCode::IoError,
                           std::format("'{}' can't be replaced", file.string())};
    }
    return {};
}

std::filesystem::file_time_type time_of(const std::filesystem::path& file) {
    std::error_code error;
    const std::filesystem::file_time_type time = std::filesystem::last_write_time(file, error);
    return error ? std::filesystem::file_time_type{} : time;
}

} // namespace

core::Result<void> EditorScene::open(std::filesystem::path file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return core::Error{core::ErrorCode::NotFound,
                           std::format("'{}' can't be read", file.string())};
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    core::Result<runtime::SceneDocument> document = runtime::SceneDocument::parse(text);
    if (!document.has_value()) {
        return core::Error{document.error().code,
                           std::format("'{}': {}", file.string(), document.error().message)};
    }
    m_document = std::move(document).value();
    m_file = std::move(file);
    m_file_time = time_of(m_file);
    m_undo.clear();
    m_redo.clear();
    m_unsaved = false;
    m_in_step = false;
    rebuild();
    return {};
}

core::Result<void> EditorScene::save() {
    if (m_file.empty()) {
        return core::Error{core::ErrorCode::InvalidArgument, "No scene is open"};
    }
    if (core::Result<void> written = write_file(m_file, m_document.to_toml());
        !written.has_value()) {
        return written;
    }
    m_file_time = time_of(m_file);
    m_unsaved = false;
    DREAM_LOG_INFO("Saved '{}'", m_file.string());
    return {};
}

core::Result<void> EditorScene::reload() {
    return open(m_file);
}

bool EditorScene::changed_on_disk() const {
    return !m_file.empty() && time_of(m_file) != m_file_time;
}

void EditorScene::undo() {
    if (m_undo.empty()) {
        return;
    }
    m_redo.push_back(std::move(m_document));
    m_document = std::move(m_undo.back());
    m_undo.pop_back();
    // The next change starts a step of its own.
    m_last_change = {};
    m_unsaved = true;
    rebuild();
}

void EditorScene::redo() {
    if (m_redo.empty()) {
        return;
    }
    m_undo.push_back(std::move(m_document));
    m_document = std::move(m_redo.back());
    m_redo.pop_back();
    m_last_change = {};
    m_unsaved = true;
    rebuild();
}

void EditorScene::begin_step() {
    m_in_step = true;
    m_step_changed = false;
}

void EditorScene::end_step() {
    m_in_step = false;
    // The next change starts a step of its own.
    m_last_change = {};
}

void EditorScene::before_change() {
    const auto now = std::chrono::steady_clock::now();
    const bool new_step =
        m_in_step ? !m_step_changed : now - m_last_change > std::chrono::milliseconds(500);
    m_step_changed = true;
    if (new_step) {
        m_undo.push_back(m_document);
        // Enough to undo a long session's slips, without keeping every scene forever.
        if (m_undo.size() > 200) {
            m_undo.erase(m_undo.begin());
        }
    }
    m_last_change = now;
    m_redo.clear();
}

void EditorScene::after_change() {
    m_unsaved = true;
    rebuild();
}

void EditorScene::rebuild() {
    core::Result<runtime::SceneLoader::ParsedScene> whole =
        m_loader.parse_text(m_document.to_toml());
    if (!whole.has_value()) {
        m_problem = whole.error().message;
        forget_gone();
        return;
    }
    // Shown and edited even when the world can't be built from them, so that can be fixed.
    m_whole = std::move(whole.value().config);
    m_used_prefabs = std::move(whole.value().prefabs);
    m_parts.clear();
    if (!m_used_prefabs.empty()) {
        for (const std::string_view name : m_whole.tables_in("entities")) {
            if (editor_panel::in_prefab(name)) {
                m_parts[std::string(split_part(name).first)].emplace_back(name);
            }
        }
    }
    forget_gone();
    runtime::SceneReferences references;
    core::Result<std::unique_ptr<runtime::World>> built = m_loader.build(m_whole, &references);
    if (!built.has_value()) {
        m_problem = built.error().message;
        return;
    }
    m_problem.clear();
    m_references = std::move(references);
    m_world = std::move(built).value();
    ++m_world_version;
}

void EditorScene::forget_gone() {
    std::erase_if(m_selected, [this](const std::string& entity) { return !exists(entity); });
}

bool EditorScene::exists(std::string_view entity) const {
    if (!editor_panel::in_prefab(entity)) {
        return m_document.entity(entity) != nullptr;
    }
    const auto parts = m_parts.find(split_part(entity).first);
    return m_document.entity(split_part(entity).first) != nullptr && parts != m_parts.end() &&
           std::ranges::find(parts->second, entity) != parts->second.end();
}

const SceneTable* EditorScene::held(std::string_view entity, std::string_view component) const {
    const auto [copy, part] = split_part(entity);
    const SceneTable* table = m_document.entity(copy);
    if (!part.empty()) {
        table = table == nullptr ? nullptr : table->table("overrides");
        table = table == nullptr ? nullptr : table->table(part);
    }
    return table == nullptr ? nullptr : table->table(component);
}

SceneTable* EditorScene::add_held(std::string_view entity, std::string_view component) {
    if (!exists(entity)) {
        return nullptr;
    }
    const auto [copy, part] = split_part(entity);
    SceneTable* table = m_document.entity(copy);
    if (!part.empty()) {
        table = &table->add_table("overrides").add_table(part);
    }
    return &table->add_table(component);
}

runtime::Entity EditorScene::entity_in_world(std::string_view name) const {
    return m_world == nullptr || name.empty() ? runtime::k_no_entity : m_world->find(name);
}

std::vector<std::string> EditorScene::entities() const {
    if (m_parts.empty()) {
        return m_document.entity_names();
    }
    std::vector<std::string> all;
    for (std::string& name : m_document.entity_names()) {
        const auto parts = m_parts.find(name);
        all.push_back(std::move(name));
        if (parts != m_parts.end()) {
            all.insert(all.end(), parts->second.begin(), parts->second.end());
        }
    }
    return all;
}

std::string EditorScene::parent(std::string_view entity) const {
    if (editor_panel::in_prefab(entity)) {
        return std::string(
            m_whole.get_string(std::format("entities.{}.parent", entity)).value_or(""));
    }
    return m_document.parent(entity);
}

std::vector<std::string> EditorScene::components(std::string_view entity) const {
    std::vector<std::string> names;
    if (editor_panel::in_prefab(entity)) {
        for (const std::string_view name : m_whole.tables_in(std::format("entities.{}", entity))) {
            names.emplace_back(name);
        }
    } else if (const SceneTable* table = m_document.entity(entity)) {
        const bool is_copy = table->value("prefab") != nullptr;
        for (const auto& [name, component] : table->tables()) {
            if (!is_copy || name != "overrides") {
                names.push_back(name);
            }
        }
    }
    return names;
}

std::vector<std::string> EditorScene::settings(std::string_view entity,
                                               std::string_view component) const {
    std::vector<std::string> keys;
    if (editor_panel::in_prefab(entity)) {
        // Those of the tables inside it too, with their names before them.
        std::vector<std::string> tables{""};
        const std::string at = std::format("entities.{}.{}", entity, component);
        while (!tables.empty()) {
            const std::string prefix = std::move(tables.back());
            tables.pop_back();
            const std::string table =
                prefix.empty() ? at : std::format("{}.{}", at, prefix.substr(0, prefix.size() - 1));
            for (const std::string_view key : m_whole.keys_in(table)) {
                keys.push_back(prefix + std::string(key));
            }
            for (const std::string_view inside : m_whole.tables_in(table)) {
                tables.push_back(std::format("{}{}.", prefix, inside));
            }
        }
    } else if (const SceneTable* table = held(entity, component)) {
        collect_settings(*table, "", keys);
    }
    return keys;
}

std::optional<core::ConfigValue> EditorScene::setting(std::string_view entity,
                                                      std::string_view component,
                                                      std::string_view key) const {
    if (editor_panel::in_prefab(entity)) {
        const core::ConfigValue* value =
            m_whole.value(std::format("entities.{}.{}.{}", entity, component, key));
        return value == nullptr ? std::nullopt : std::optional<core::ConfigValue>(*value);
    }
    const auto [path, last] = split_key(key);
    const SceneTable* table = find_table(held(entity, component), path);
    if (table == nullptr) {
        return std::nullopt;
    }
    const core::ConfigValue* value = table->value(last);
    return value == nullptr ? std::nullopt : std::optional<core::ConfigValue>(*value);
}

void EditorScene::set_setting(std::string_view entity, std::string_view component,
                              std::string_view key, core::ConfigValue value) {
    const std::vector<std::string> present = components(entity);
    if (std::ranges::find(present, component) == present.end()) {
        return;
    }
    before_change();
    if (component == "transform") {
        m_unsaved = true;
        if (set_place(entity, key, value)) {
            rebuild();
        }
        return;
    }
    SceneTable* table = add_held(entity, component);
    const auto [path, last] = split_key(key);
    for (const std::string& part : path) {
        table = &table->add_table(part);
    }
    table->set(last, std::move(value));
    after_change();
}

bool EditorScene::set_place(std::string_view entity, std::string_view key,
                            const core::ConfigValue& value) {
    SceneTable* table = add_held(entity, "transform");
    if (table == nullptr) {
        return false;
    }
    table->set(key, value);
    const auto* list = std::get_if<std::vector<double>>(&value);
    const bool known = key == "position" || key == "rotation" || key == "scale";
    const runtime::Entity found = entity_in_world(entity);
    if (!m_problem.empty() || !known || list == nullptr || list->size() != 3 ||
        found == runtime::k_no_entity) {
        return true;
    }
    m_whole.set(std::format("entities.{}.transform.{}", entity, key), value);
    auto& transform = m_world->registry().get<runtime::Transform>(found);
    const core::Vec3 read = vec3_of(&value, {});
    if (key == "position") {
        transform.position = read;
    } else if (key == "rotation") {
        transform.rotation = runtime::quat_from_euler_degrees(read);
    } else {
        transform.scale = read;
    }
    return false;
}

void EditorScene::place(std::span<const std::pair<std::string, runtime::Transform>> places) {
    struct Change {
        std::string entity;
        std::string_view key;
        core::ConfigValue value;
    };
    std::vector<Change> changes;
    for (const auto& [entity, to] : places) {
        if (!exists(entity)) {
            continue;
        }
        const auto now = [&](std::string_view key, core::Vec3 fallback) {
            const auto value = setting(entity, "transform", key);
            return vec3_of(value.has_value() ? &*value : nullptr, fallback);
        };
        const auto change = [&](std::string_view key, core::ConfigValue value,
                                core::Vec3 fallback) {
            if (value != list_of(now(key, fallback), 1.0e4)) {
                changes.push_back(Change{entity, key, std::move(value)});
            }
        };
        change("position", list_of(to.position, 1.0e4), {});
        // The same turn has many degrees, so those written stay unless it is another.
        const core::Quat turned = runtime::quat_from_euler_degrees(now("rotation", {}));
        if (std::abs(core::dot(turned, core::normalized(to.rotation))) < 0.99999995f) {
            changes.push_back(Change{
                entity, "rotation", list_of(runtime::euler_degrees_from_quat(to.rotation), 1.0e3)});
        }
        change("scale", list_of(to.scale, 1.0e4), {1.0f, 1.0f, 1.0f});
    }
    if (changes.empty()) {
        return;
    }
    before_change();
    m_unsaved = true;
    bool build = false;
    for (const Change& change : changes) {
        build = set_place(change.entity, change.key, change.value) || build;
    }
    if (build) {
        rebuild();
    }
}

bool EditorScene::overridden(std::string_view entity, std::string_view component,
                             std::string_view key) const {
    if (!editor_panel::in_prefab(entity)) {
        return false;
    }
    const auto [path, last] = split_key(key);
    const SceneTable* table = find_table(held(entity, component), path);
    return table != nullptr && table->value(last) != nullptr;
}

void EditorScene::remove_setting(std::string_view entity, std::string_view component,
                                 std::string_view key) {
    const auto [path, last] = split_key(key);
    const SceneTable* present = find_table(held(entity, component), path);
    if (present == nullptr || present->value(last) == nullptr) {
        return;
    }
    before_change();
    SceneTable* table = add_held(entity, component);
    for (const std::string& part : path) {
        table = &table->add_table(part);
    }
    table->remove(last);
    after_change();
}

void EditorScene::add_component(std::string_view entity, std::string_view component) {
    const std::vector<std::string> present = components(entity);
    if (!exists(entity) || std::ranges::find(present, component) != present.end() ||
        !runtime::SceneDocument::valid_name(component)) {
        return;
    }
    before_change();
    SceneTable& added = *add_held(entity, component);
    // The settings a component must have, such as a mesh's model, start empty, so the scene
    // shows what is missing rather than failing silently.
    if (const core::ComponentInfo* info = m_loader.component(component)) {
        for (const core::FieldInfo& field : info->fields) {
            const auto* text = std::get_if<std::string>(&field.fallback);
            if (text != nullptr && text->empty() && field.kind == core::FieldKind::Asset) {
                added.set(field.name, std::string());
            }
        }
    }
    after_change();
}

void EditorScene::remove_component(std::string_view entity, std::string_view component) {
    // Of a prefab's entity, only what the scene changes in it.
    if (held(entity, component) == nullptr) {
        return;
    }
    before_change();
    const auto [copy, part] = split_part(entity);
    SceneTable* table = m_document.entity(copy);
    if (!part.empty()) {
        table = table->table("overrides")->table(part);
    }
    table->remove_table(component);
    after_change();
}

std::string EditorScene::add_entity(std::string_view name) {
    before_change();
    std::string added = m_document.add_entity(name);
    m_selected = {added};
    after_change();
    return added;
}

void EditorScene::remove_entity(std::string_view entity) {
    if (m_document.entity(entity) == nullptr) {
        return;
    }
    before_change();
    m_document.remove_entity(entity);
    after_change();
}

core::Result<void> EditorScene::rename_entity(std::string_view from, std::string_view to) {
    runtime::SceneDocument before = m_document;
    core::Result<void> renamed = m_document.rename_entity(from, to);
    if (!renamed.has_value() || from == to) {
        return renamed;
    }
    // The components that name it, such as a joint's other body, name it as it is now. Kept up to
    // date here too, for another rename while the world can't be built.
    const std::map<std::string, std::string> names{{std::string(from), std::string(to)}};
    runtime::SceneReferences references;
    for (const auto& [owner, components] : m_references) {
        const std::string owner_now = renamed_as(owner, names);
        const auto [outer, part] = split_part(owner_now);
        for (const auto& [component, named] : components) {
            if (SceneTable* table = component_in(m_document.entity(outer), part, component)) {
                rename_in(*table, named, names);
            }
            for (const std::string& name : named) {
                references[owner_now][component].push_back(renamed_as(name, names));
            }
        }
    }
    std::swap(before, m_document);
    before_change();
    m_document = std::move(before);
    m_references = std::move(references);
    for (std::string& selected : m_selected) {
        selected = renamed_as(selected, names);
    }
    after_change();
    return {};
}

core::Result<void> EditorScene::set_parent(std::string_view entity, std::string_view parent) {
    runtime::SceneDocument before = m_document;
    core::Result<void> set = m_document.set_parent(entity, parent);
    if (!set.has_value()) {
        return set;
    }
    std::swap(before, m_document);
    before_change();
    m_document = std::move(before);
    after_change();
    return {};
}

std::vector<core::ComponentInfo> EditorScene::component_types() const {
    return m_loader.components();
}

const core::ComponentInfo* EditorScene::component_type(std::string_view component) const {
    return m_loader.component(component);
}

void EditorScene::select(std::string_view entity) {
    if (!m_select_adds) {
        m_selected.clear();
    }
    if (!exists(entity)) {
        return;
    }
    const auto found = std::ranges::find(m_selected, entity);
    if (found != m_selected.end()) {
        m_selected.erase(found);
    } else {
        m_selected.emplace_back(entity);
    }
}

std::vector<std::string> EditorScene::selected_roots() const {
    const std::set<std::string, std::less<>> chosen(m_selected.begin(), m_selected.end());
    std::vector<std::string> roots;
    for (const std::string& entity : m_selected) {
        bool inside = false;
        std::set<std::string> seen{entity};
        for (std::string above = parent(entity); !above.empty() && seen.insert(above).second;
             above = parent(above)) {
            inside = inside || chosen.contains(above);
        }
        if (!inside) {
            roots.push_back(entity);
        }
    }
    return roots;
}

std::vector<std::string> EditorScene::with_inside(std::vector<std::string> entities) const {
    std::set<std::string> all(entities.begin(), entities.end());
    const std::vector<std::string> names = m_document.entity_names();
    for (bool grew = true; grew;) {
        grew = false;
        for (const std::string& name : names) {
            if (!all.contains(name) && all.contains(m_document.parent(name))) {
                all.insert(name);
                grew = true;
            }
        }
    }
    std::vector<std::string> ordered;
    std::ranges::copy_if(names, std::back_inserter(ordered),
                         [&](const std::string& name) { return all.contains(name); });
    return ordered;
}

EditorScene::Copied EditorScene::copy(const std::vector<std::string>& roots) const {
    Copied copied;
    for (const std::string& name : with_inside(roots)) {
        copied.entities.emplace_back(name, *m_document.entity(name));
    }
    for (const auto& reference : m_references) {
        // Of a copy of a prefab, what its parts name too.
        const std::string_view outer = split_part(reference.first).first;
        if (std::ranges::any_of(copied.entities,
                                [&](const auto& entity) { return entity.first == outer; })) {
            copied.references.insert(reference);
        }
    }
    return copied;
}

std::string EditorScene::new_name(std::string_view like) const {
    // "crate_2" gives "crate_3" rather than "crate_2_2".
    std::string_view base = like;
    const std::size_t end = like.find_last_not_of("0123456789");
    if (end != std::string_view::npos && end > 0 && end + 1 < like.size() && like[end] == '_') {
        base = like.substr(0, end);
    }
    if (m_document.entity(like) == nullptr) {
        return std::string(like);
    }
    for (int number = 2;; ++number) {
        std::string name = std::format("{}_{}", base, number);
        if (m_document.entity(name) == nullptr) {
            return name;
        }
    }
}

void EditorScene::add_copies(const Copied& copied) {
    if (copied.entities.empty()) {
        return;
    }
    before_change();
    std::map<std::string, std::string> renamed;
    for (const auto& [name, table] : copied.entities) {
        renamed.emplace(name, m_document.add_entity(new_name(name)));
    }
    m_selected.clear();
    for (const auto& [name, table] : copied.entities) {
        const std::string& added = renamed.at(name);
        SceneTable& entity = *m_document.entity(added);
        entity = table;
        const core::ConfigValue* parent_value = table.value("parent");
        const auto* above =
            parent_value == nullptr ? nullptr : std::get_if<std::string>(parent_value);
        const auto new_above = above == nullptr ? renamed.end() : renamed.find(*above);
        if (new_above != renamed.end()) {
            entity.set("parent", new_above->second);
        } else {
            m_selected.push_back(added);
            // Another scene may not have what they were inside of.
            if (above != nullptr && !exists(*above)) {
                entity.remove("parent");
            }
        }
    }
    for (const auto& [owner, components] : copied.references) {
        const auto [outer, part] = split_part(owner);
        SceneTable* entity = m_document.entity(renamed.at(std::string(outer)));
        for (const auto& [component, names] : components) {
            if (SceneTable* inside = component_in(entity, part, component)) {
                rename_in(*inside, names, renamed);
            }
        }
    }
    after_change();
}

void EditorScene::copy_selected() {
    std::vector<std::string> roots = selected_roots();
    // A prefab's entity is only ever part of its copy.
    std::erase_if(roots, editor_panel::in_prefab);
    if (!roots.empty()) {
        m_copied = copy(roots);
    }
}

void EditorScene::paste() {
    add_copies(m_copied);
}

void EditorScene::duplicate_selected() {
    std::vector<std::string> roots = selected_roots();
    std::erase_if(roots, editor_panel::in_prefab);
    add_copies(copy(roots));
}

void EditorScene::remove_selected() {
    const std::vector<std::string> chosen = m_selected;
    if (std::ranges::all_of(chosen, editor_panel::in_prefab)) {
        return;
    }
    before_change();
    for (const std::string& entity : chosen) {
        m_document.remove_entity(entity);
    }
    after_change();
}

std::vector<std::string> EditorScene::prefabs() const {
    const auto now = std::chrono::steady_clock::now();
    if (m_prefabs_found.has_value() && now - *m_prefabs_found < std::chrono::seconds(1)) {
        return m_prefabs;
    }
    m_prefabs_found = now;
    std::set<std::string> found;
    for (const std::filesystem::path& folder : m_asset_folders) {
        std::error_code error;
        for (std::filesystem::recursive_directory_iterator file(folder / "prefabs", error), end;
             !error && file != end; file.increment(error)) {
            if (file->path().extension() == ".toml") {
                found.insert("assets:/" + file->path().lexically_relative(folder).generic_string());
            }
        }
    }
    m_prefabs.assign(found.begin(), found.end());
    return m_prefabs;
}

std::string EditorScene::prefab(std::string_view entity) const {
    if (editor_panel::in_prefab(entity)) {
        return {};
    }
    const SceneTable* table = m_document.entity(entity);
    const core::ConfigValue* value = table == nullptr ? nullptr : table->value("prefab");
    const auto* path = value == nullptr ? nullptr : std::get_if<std::string>(value);
    return path == nullptr ? std::string() : *path;
}

std::string EditorScene::own_path() const {
    for (const std::filesystem::path& folder : m_asset_folders) {
        const std::filesystem::path relative = m_file.lexically_relative(folder);
        if (!relative.empty() && *relative.begin() != "..") {
            return "assets:/" + relative.generic_string();
        }
    }
    return {};
}

core::Result<void> EditorScene::add_prefab(std::string_view path) {
    const std::string copy_text =
        std::format("[entities.copy]\nprefab = {}\n", runtime::toml_value(std::string(path)));
    const auto used = m_loader.parse_text(copy_text);
    if (!used.has_value()) {
        return used.error();
    }
    const std::string own = own_path();
    if (!own.empty() &&
        std::ranges::find(used.value().prefabs, own) != used.value().prefabs.end()) {
        return scene_error("A prefab can't hold itself");
    }
    before_change();
    const std::filesystem::path file(path);
    const std::string added = m_document.add_entity(new_name(file.stem().string()));
    SceneTable& table = *m_document.entity(added);
    table.set("prefab", std::string(path));
    table.add_table("transform").set("position", list_of(m_place_for_new, 1.0e2));
    m_selected = {added};
    after_change();
    return {};
}

core::Result<void> EditorScene::make_prefab(std::string_view name) {
    const std::vector<std::string> roots = selected_roots();
    if (roots.empty()) {
        return scene_error("Select the entities that the prefab will hold");
    }
    if (std::ranges::any_of(roots, editor_panel::in_prefab)) {
        return scene_error("What is inside a prefab can't be part of another");
    }
    if (!runtime::SceneDocument::valid_name(name)) {
        return scene_error("A prefab's name has letters, digits, underscores and dashes");
    }
    if (!m_problem.empty()) {
        return scene_error("Correct the scene first");
    }
    const std::string above = parent(roots.back());
    if (std::ranges::any_of(roots,
                            [&](const std::string& root) { return parent(root) != above; })) {
        return scene_error("They must be inside the same entity, or all at the top");
    }
    const std::string path = std::format("assets:/prefabs/{}.toml", name);
    if (m_asset_folders.empty() || own_path() == path) {
        return scene_error("There is nowhere to put it");
    }
    m_prefabs_found.reset();
    const std::vector<std::string> existing = prefabs();
    if (std::ranges::find(existing, path) != existing.end()) {
        return scene_error(std::format("There is already a prefab '{}'", name));
    }

    const Copied moved = copy(roots);
    const auto is_moved = [&](std::string_view entity) {
        const std::string_view outer = split_part(entity).first;
        return std::ranges::any_of(moved.entities,
                                   [&](const auto& other) { return other.first == outer; });
    };
    for (const auto& [entity, components] : m_references) {
        for (const auto& [component, names] : components) {
            for (const std::string& other : names) {
                if (is_moved(entity) != is_moved(other)) {
                    return scene_error(std::format("The {} of '{}' names '{}': both must be in the "
                                                   "prefab, or neither",
                                                   component, entity, other));
                }
            }
        }
    }

    // The copy goes where the main one is. Alone, that one gives its turn too, so the prefab's own
    // is straight.
    const auto place_of = [&](const std::string& entity, std::string_view key) {
        const auto value = setting(entity, "transform", key);
        return vec3_of(value.has_value() ? &*value : nullptr, {});
    };
    const core::Vec3 middle = place_of(roots.back(), "position");
    const core::Vec3 turned = roots.size() == 1 ? place_of(roots.back(), "rotation") : core::Vec3{};
    runtime::SceneDocument prefab;
    for (const auto& [entity, table] : moved.entities) {
        SceneTable& inside = *prefab.entity(prefab.add_entity(entity));
        inside = table;
        if (std::ranges::find(roots, entity) == roots.end()) {
            continue;
        }
        inside.remove("parent");
        if (roots.size() == 1) {
            if (SceneTable* transform = inside.table("transform")) {
                transform->remove("position");
                transform->remove("rotation");
            }
        } else {
            inside.add_table("transform")
                .set("position", list_of(place_of(entity, "position") - middle, 1.0e4));
        }
    }
    const std::filesystem::path folder = m_asset_folders.front() / "prefabs";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (core::Result<void> written =
            write_file(folder / (std::string(name) + ".toml"), prefab.to_toml());
        !written.has_value()) {
        return written;
    }
    m_prefabs_found.reset();

    before_change();
    for (const auto& [entity, table] : moved.entities) {
        m_document.remove_entity(entity);
    }
    const std::string added = m_document.add_entity(new_name(name));
    SceneTable& table = *m_document.entity(added);
    if (!above.empty()) {
        table.set("parent", above);
    }
    table.set("prefab", path);
    SceneTable& transform = table.add_table("transform");
    transform.set("position", list_of(middle, 1.0e4));
    if (core::length(turned) > 0.0f) {
        transform.set("rotation", list_of(turned, 1.0e3));
    }
    m_selected = {added};
    after_change();
    return {};
}

core::Result<void> EditorScene::edit_prefab(std::string_view path) {
    if (m_unsaved) {
        return scene_error("Save the scene, or revert it, before opening another");
    }
    constexpr std::string_view k_assets = "assets:/";
    if (!path.starts_with(k_assets)) {
        return scene_error(std::format("'{}' isn't one of the project's assets", path));
    }
    // The last folder that has it is the one the game reads.
    for (auto folder = m_asset_folders.rbegin(); folder != m_asset_folders.rend(); ++folder) {
        const std::filesystem::path file = *folder / std::string(path.substr(k_assets.size()));
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error)) {
            continue;
        }
        const std::filesystem::path from = m_file;
        if (core::Result<void> opened = open(file); !opened.has_value()) {
            return opened;
        }
        m_came_from.push_back(from);
        return {};
    }
    return core::Error{core::ErrorCode::NotFound, std::format("'{}' isn't there", path)};
}

core::Result<void> EditorScene::go_back() {
    if (m_came_from.empty()) {
        return {};
    }
    if (m_unsaved) {
        return scene_error("Save the prefab, or revert it, before going back");
    }
    core::Result<void> opened = open(m_came_from.back());
    if (opened.has_value()) {
        m_came_from.pop_back();
    }
    return opened;
}

} // namespace dream::editor
