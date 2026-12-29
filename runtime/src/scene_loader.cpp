#include "dream/runtime/scene_loader.h"

#include "dream/core/clock.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/profile.h"
#include "dream/runtime/prefab.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <iterator>
#include <numbers>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dream::runtime {

core::Error scene_error(std::string message) {
    return core::Error{core::ErrorCode::ParseError, std::move(message)};
}

void SettingReader::angle(std::string_view key, std::optional<float>& into) {
    if (failed() || !m_data.has(key)) {
        return;
    }
    float degrees = 0.0f;
    number(key, degrees);
    if (!failed()) {
        into = core::radians(degrees);
    }
}

void SettingReader::whole(std::string_view key, std::uint32_t& into) {
    float value = static_cast<float>(into);
    number(key, value);
    if (failed()) {
        return;
    }
    if (value < 0.0f || value != std::floor(value) || value > 16777216.0f) {
        fail(std::format("'{}' must be a whole number, 0 or more", key));
        return;
    }
    into = static_cast<std::uint32_t>(value);
}

void SettingReader::integer(std::string_view key, std::int32_t& into) {
    float value = static_cast<float>(into);
    number(key, value);
    if (failed()) {
        return;
    }
    if (value != std::floor(value) || std::abs(value) > 1.0e6f) {
        fail(std::format("'{}' must be a whole number", key));
        return;
    }
    into = static_cast<std::int32_t>(value);
}

void SettingReader::fail(std::string message) {
    if (!m_failed.has_value()) {
        m_failed = scene_error(std::move(message));
    }
}

namespace {

core::Result<void> read_transform(ComponentContext& context) {
    const core::Result<core::Vec3> position = context.data.vec3("position", core::Vec3{});
    if (!position.has_value()) {
        return position.error();
    }
    const core::Result<core::Vec3> rotation = context.data.vec3("rotation", core::Vec3{});
    if (!rotation.has_value()) {
        return rotation.error();
    }
    const core::Result<core::Vec3> scale =
        context.data.vec3("scale", core::Vec3{1.0f, 1.0f, 1.0f});
    if (!scale.has_value()) {
        return scale.error();
    }

    context.world.registry().replace<Transform>(context.entity, position.value(),
                                                quat_from_euler_degrees(rotation.value()),
                                                scale.value());
    return {};
}

} // namespace

namespace {

// Reads an entity's own settings, which are only its parent.
core::Result<void> link_parent(const core::Config& config, std::string_view name, World& world,
                               Entity entity, const SceneNames& names) {
    const std::string prefix = std::format("entities.{}", name);
    for (const std::string_view key : config.keys_in(prefix)) {
        if (key != "parent") {
            return scene_error(std::format("Entity '{}': unknown setting '{}'", name, key));
        }
        const std::optional<std::string_view> parent_name =
            config.get_string(std::format("{}.parent", prefix));
        if (!parent_name.has_value()) {
            return scene_error(std::format("Entity '{}': 'parent' must be a string", name));
        }
        const auto parent = names.find(std::string(*parent_name));
        if (parent == names.end()) {
            return scene_error(
                std::format("Entity '{}': no entity named '{}'", name, *parent_name));
        }
        if (const core::Result<void> linked = world.set_parent(entity, parent->second);
            !linked.has_value()) {
            return scene_error(std::format("Entity '{}': {}", name, linked.error().message));
        }
    }
    return {};
}

} // namespace

core::Quat quat_from_euler_degrees(core::Vec3 degrees) {
    const core::Quat x =
        core::quat_from_axis_angle(core::Vec3{1.0f, 0.0f, 0.0f}, core::radians(degrees.x));
    const core::Quat y =
        core::quat_from_axis_angle(core::Vec3{0.0f, 1.0f, 0.0f}, core::radians(degrees.y));
    const core::Quat z =
        core::quat_from_axis_angle(core::Vec3{0.0f, 0.0f, 1.0f}, core::radians(degrees.z));
    return core::normalized(y * x * z);
}

core::Vec3 euler_degrees_from_quat(core::Quat rotation) {
    const core::Quat q = core::normalized(rotation);
    const core::Vec3 x = core::rotate(q, core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Vec3 y = core::rotate(q, core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Vec3 z = core::rotate(q, core::Vec3{0.0f, 0.0f, 1.0f});
    const auto degrees = [](float radians) { return radians * 180.0f / std::numbers::pi_v<float>; };
    // Looking straight up or down, a turn around Y and one around Z are the same.
    if (std::abs(z.y) > 0.99999f) {
        return {z.y < 0.0f ? 90.0f : -90.0f, degrees(std::atan2(-x.z, x.x)), 0.0f};
    }
    return {degrees(std::asin(-z.y)), degrees(std::atan2(z.x, z.z)), degrees(std::atan2(x.y, y.y))};
}

Entity ComponentContext::find(std::string_view name) const {
    if (names != nullptr) {
        std::string_view scope = inside;
        while (true) {
            std::string whole = scope.empty()
                                    ? std::string(name)
                                    : std::format("{}{}{}", scope, k_prefab_separator, name);
            if (const auto found = names->find(whole); found != names->end()) {
                if (needs != nullptr) {
                    needs->push_back(std::move(whole));
                }
                return found->second;
            }
            if (scope.empty()) {
                break;
            }
            const std::size_t end = scope.rfind(k_prefab_separator);
            scope = scope.substr(0, end == std::string_view::npos ? 0 : end);
        }
    }
    return world.find(name);
}

std::string ComponentData::full_key(std::string_view key) const {
    return std::format("{}.{}", m_prefix, key);
}

core::Result<float> ComponentData::number(std::string_view key, float fallback) const {
    const std::string name = full_key(key);
    if (!m_config.contains(name)) {
        return fallback;
    }
    const std::optional<double> value = m_config.get_float(name);
    if (!value.has_value()) {
        return scene_error(std::format("'{}' must be a number", key));
    }
    return static_cast<float>(*value);
}

core::Result<bool> ComponentData::flag(std::string_view key, bool fallback) const {
    const std::string name = full_key(key);
    if (!m_config.contains(name)) {
        return fallback;
    }
    const std::optional<bool> value = m_config.get_bool(name);
    if (!value.has_value()) {
        return scene_error(std::format("'{}' must be true or false", key));
    }
    return *value;
}

core::Result<core::Vec2> ComponentData::vec2(std::string_view key, core::Vec2 fallback) const {
    const std::string name = full_key(key);
    if (!m_config.contains(name)) {
        return fallback;
    }
    const auto values = m_config.get_float_list(name);
    if (!values.has_value() || values->size() != 2) {
        return scene_error(std::format("'{}' must be a list of two numbers", key));
    }
    return core::Vec2{static_cast<float>((*values)[0]), static_cast<float>((*values)[1])};
}

core::Result<core::Vec3> ComponentData::vec3(std::string_view key, core::Vec3 fallback) const {
    const std::string name = full_key(key);
    if (!m_config.contains(name)) {
        return fallback;
    }
    const auto values = m_config.get_float_list(name);
    if (!values.has_value() || values->size() != 3) {
        return scene_error(std::format("'{}' must be a list of three numbers", key));
    }
    return core::Vec3{static_cast<float>((*values)[0]), static_cast<float>((*values)[1]),
                      static_cast<float>((*values)[2])};
}

core::Result<std::string> ComponentData::text(std::string_view key) const {
    const std::optional<std::string_view> value = m_config.get_string(full_key(key));
    if (!value.has_value()) {
        return scene_error(std::format("'{}' must be a string", key));
    }
    return std::string(*value);
}

core::Result<std::string> ComponentData::text(std::string_view key,
                                              std::string_view fallback) const {
    if (!has(key)) {
        return std::string(fallback);
    }
    return text(key);
}

core::Result<std::vector<std::string>> ComponentData::strings(std::string_view key) const {
    const auto values = m_config.get_string_list(full_key(key));
    if (!values.has_value()) {
        return scene_error(std::format("'{}' must be a list of strings", key));
    }
    return std::vector<std::string>(values->begin(), values->end());
}

core::Result<std::vector<float>> ComponentData::numbers(std::string_view key) const {
    const auto values = m_config.get_float_list(full_key(key));
    if (!values.has_value()) {
        return scene_error(std::format("'{}' must be a list of numbers", key));
    }
    std::vector<float> numbers;
    numbers.reserve(values->size());
    for (const double value : *values) {
        numbers.push_back(static_cast<float>(value));
    }
    return numbers;
}

std::vector<std::string> ComponentData::tables() const {
    std::vector<std::string> names;
    for (const std::string_view name : m_config.tables_in(m_prefix)) {
        names.emplace_back(name);
    }
    return names;
}

std::vector<std::string> ComponentData::keys() const {
    std::vector<std::string> names;
    for (const std::string_view name : m_config.keys_in(m_prefix)) {
        names.emplace_back(name);
    }
    return names;
}

core::Result<void>
ComponentData::check_keys(std::initializer_list<std::string_view> known) const {
    for (const std::string_view key : m_config.keys_in(m_prefix)) {
        if (std::find(known.begin(), known.end(), key) == known.end()) {
            return scene_error(std::format("unknown setting '{}'", key));
        }
    }
    // Tables inside the component, such as an animator's clips, only where it names them.
    for (const std::string_view table : m_config.tables_in(m_prefix)) {
        if (std::find(known.begin(), known.end(), table) == known.end()) {
            return scene_error(std::format("unexpected table '{}'", table));
        }
    }
    return {};
}

namespace {

core::Result<SceneLoader::ParsedScene>
parse_scene(std::string_view text,
            const std::function<core::Result<std::vector<std::byte>>(std::string_view)>& read) {
    core::Result<core::Config> parsed = core::Config::parse(text);
    if (!parsed.has_value()) {
        return parsed.error();
    }
    SceneLoader::ParsedScene scene{.config = std::move(parsed).value(), .prefabs = {}};
    if (!has_prefabs(scene.config)) {
        return scene;
    }
    const PrefabReader read_prefab =
        [&](std::string_view path) -> core::Result<std::shared_ptr<const core::Config>> {
        const auto bytes = read(path);
        if (!bytes.has_value()) {
            return bytes.error();
        }
        core::Result<core::Config> prefab = core::Config::parse(std::string_view(
            reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
        if (!prefab.has_value()) {
            return prefab.error();
        }
        return std::make_shared<const core::Config>(std::move(prefab).value());
    };
    core::Result<core::Config> whole = expand_prefabs(scene.config, read_prefab, scene.prefabs);
    if (!whole.has_value()) {
        return whole.error();
    }
    scene.config = std::move(whole).value();
    return scene;
}

} // namespace

// A scene file, parsed on a loading thread, with its prefabs in place.
struct SceneLoad::File {
    std::shared_ptr<const core::Config> config;
    std::vector<std::string> prefabs;

    static core::Result<AssetFinisher<File>> prepare(AssetPrepareContext& context) {
        const auto bytes = context.files.read(context.path);
        if (!bytes.has_value()) {
            return bytes.error();
        }
        core::Result<SceneLoader::ParsedScene> parsed =
            parse_scene(std::string_view(reinterpret_cast<const char*>(bytes.value().data()),
                                         bytes.value().size()),
                        [&](std::string_view path) { return context.files.read(path); });
        if (!parsed.has_value()) {
            return parsed.error();
        }
        const File file{.config =
                            std::make_shared<const core::Config>(std::move(parsed.value().config)),
                        .prefabs = std::move(parsed.value().prefabs)};
        return AssetFinisher<File>([file](AssetLoadContext&) -> core::Result<std::optional<File>> {
            return std::optional<File>(file);
        });
    }
};

SceneLoader::SceneLoader(VirtualFileSystem& files, AssetManager& assets)
    : m_files(files), m_assets(assets) {
    m_assets.register_background_loader<SceneLoad::File>(&SceneLoad::File::prepare);

    using core::FieldInfo;
    using core::FieldKind;
    const auto vec3 = [](double x, double y, double z) {
        return core::ConfigValue{std::vector<double>{x, y, z}};
    };
    register_component(
        "transform", &read_transform,
        {FieldInfo{.name = "position", .kind = FieldKind::Vec3, .fallback = vec3(0, 0, 0)},
         FieldInfo{.name = "rotation",
                   .kind = FieldKind::Vec3,
                   .fallback = vec3(0, 0, 0),
                   .help = "Degrees around X, Y and Z, applied Y, then X, then Z"},
         FieldInfo{.name = "scale", .kind = FieldKind::Vec3, .fallback = vec3(1, 1, 1)}});
}

void SceneLoader::register_component(std::string name, ComponentReader reader,
                                     std::vector<core::FieldInfo> fields) {
    core::ComponentInfo info{.name = name, .fields = std::move(fields)};
    m_readers.insert_or_assign(std::move(name),
                               Registered{.reader = std::move(reader), .info = std::move(info)});
}

std::vector<core::ComponentInfo> SceneLoader::components() const {
    std::vector<core::ComponentInfo> infos;
    for (const auto& [name, registered] : m_readers) {
        infos.push_back(registered.info);
    }
    return infos;
}

const core::ComponentInfo* SceneLoader::component(std::string_view name) const {
    const auto found = m_readers.find(name);
    return found == m_readers.end() ? nullptr : &found->second.info;
}

core::Result<void> SceneLoader::read_component(const core::Config& config,
                                               std::string_view entity_name,
                                               std::string_view component, World& world,
                                               Entity entity, const SceneNames& names,
                                               std::vector<std::string>* needs) {
    const auto reader = m_readers.find(component);
    if (reader == m_readers.end()) {
        if (m_skip_unknown) {
            return {};
        }
        return scene_error(
            std::format("Entity '{}': unknown component '{}'", entity_name, component));
    }
    const ComponentData data(config, std::format("entities.{}.{}", entity_name, component));
    const std::size_t inside = entity_name.rfind(k_prefab_separator);
    ComponentContext context{world,
                             entity,
                             data,
                             m_assets,
                             &names,
                             needs,
                             entity_name.substr(0, inside == std::string_view::npos ? 0 : inside)};
    if (const core::Result<void> read = reader->second.reader(context); !read.has_value()) {
        return core::Error{read.error().code,
                           std::format("Entity '{}', component '{}': {}", entity_name, component,
                                       read.error().message)};
    }
    return {};
}

std::vector<std::string> SceneLoader::changed_scenes() {
    std::vector<std::string> changed;
    const auto update = [this](const std::string& path, std::int64_t& version) {
        const std::int64_t now = m_files.version(path).value_or(version);
        return std::exchange(version, now) != now;
    };
    for (auto& [path, loaded] : m_loaded) {
        bool any = update(path, loaded.version);
        for (auto& [prefab, version] : loaded.prefabs) {
            any = update(prefab, version) || any;
        }
        if (any) {
            changed.push_back(path);
        }
    }
    return changed;
}

void SceneLoader::note_prefabs(std::string_view path, const std::vector<std::string>& prefabs) {
    std::map<std::string, std::int64_t> versions;
    for (const std::string& prefab : prefabs) {
        versions.emplace(prefab, m_files.version(prefab).value_or(0));
    }
    m_loaded[std::string(path)].prefabs = std::move(versions);
}

core::Result<std::unique_ptr<World>> SceneLoader::load(std::string_view path) {
    DREAM_PROFILE_ZONE_DETAIL("Load scene", path);
    // Before reading, so a change while it loads is still seen.
    m_loaded[std::string(path)].version = m_files.version(path).value_or(0);
    const auto bytes = m_files.read(path);
    if (!bytes.has_value()) {
        return bytes.error();
    }

    const auto in_scene = [path](const core::Error& error) {
        return core::Error{error.code, std::format("Scene '{}': {}", path, error.message)};
    };
    const core::Result<ParsedScene> scene = parse_text(std::string_view(
        reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
    if (!scene.has_value()) {
        return in_scene(scene.error());
    }
    note_prefabs(path, scene.value().prefabs);
    core::Result<std::unique_ptr<World>> world = build(scene.value().config);
    if (!world.has_value()) {
        return in_scene(world.error());
    }
    return world;
}

core::Result<std::unique_ptr<World>> SceneLoader::parse(std::string_view text) {
    const core::Result<ParsedScene> scene = parse_text(text);
    if (!scene.has_value()) {
        return scene.error();
    }
    return build(scene.value().config);
}

core::Result<SceneLoader::ParsedScene> SceneLoader::parse_text(std::string_view text) const {
    return parse_scene(text, [this](std::string_view path) { return m_files.read(path); });
}

core::Result<std::unique_ptr<World>> SceneLoader::build(const core::Config& config,
                                                        SceneReferences* references) {
    auto world = std::make_unique<World>();
    const std::vector<std::string_view> entity_names = config.tables_in("entities");

    // Every entity exists before any parent link, so the order in the file doesn't matter.
    SceneNames names;
    for (const std::string_view name : entity_names) {
        names.emplace(name, world->create_entity(name));
    }

    for (const std::string_view name : entity_names) {
        const Entity entity = names.at(std::string(name));
        if (core::Result<void> linked = link_parent(config, name, *world, entity, names);
            !linked.has_value()) {
            return linked.error();
        }
        for (const std::string_view component :
             config.tables_in(std::format("entities.{}", name))) {
            std::vector<std::string> needs;
            if (const core::Result<void> read =
                    read_component(config, name, component, *world, entity, names, &needs);
                !read.has_value()) {
                return read.error();
            }
            if (references != nullptr && !needs.empty()) {
                (*references)[std::string(name)][std::string(component)] = std::move(needs);
            }
        }
    }

    world->update_transforms();
    return world;
}

std::unique_ptr<SceneLoad> SceneLoader::load_in_background(std::string_view path, World* into,
                                                           SceneEdits edits) {
    // Before reading, so a change while it loads is still seen.
    m_loaded[std::string(path)].version = m_files.version(path).value_or(0);
    return std::unique_ptr<SceneLoad>(
        new SceneLoad(*this, std::string(path), into, std::move(edits)));
}

SceneLoad::SceneLoad(SceneLoader& scenes, std::string path, World* into, SceneEdits edits)
    : m_scenes(scenes), m_path(std::move(path)),
      m_file(scenes.m_assets.load_in_background<File>(m_path)), m_edits(std::move(edits)),
      m_world(into) {
    if (m_world == nullptr) {
        m_own_world = std::make_unique<World>();
        m_world = m_own_world.get();
    }
    m_world_lifetime = m_world->lifetime();
}

SceneLoad::~SceneLoad() {
    if (!done()) {
        remove_entities();
    }
}

void SceneLoad::remove_entities() {
    if (!m_world_lifetime.expired()) {
        for (const Entity entity : m_entities) {
            m_world->destroy_entity(entity);
        }
    }
    m_entities.clear();
}

void SceneLoad::fail(core::Error error) {
    m_error = core::Error{error.code, std::format("Scene '{}': {}", m_path, error.message)};
    remove_entities();
    m_step = Step::Done;
}

bool SceneLoad::update(double seconds) {
    if (done()) {
        return true;
    }
    DREAM_PROFILE_ZONE_DETAIL("Load scene in background", m_path);
    if (m_world_lifetime.expired()) {
        fail(core::Error{core::ErrorCode::InvalidArgument, "its world is gone"});
        return true;
    }
    const core::TimePoint start = core::now();
    const auto time_left = [&] {
        return std::chrono::duration<double>(core::now() - start).count() < seconds;
    };
    // A step that ends goes on with the next while there is time.
    while (!done()) {
        const Step before = m_step;
        switch (m_step) {
        case Step::Reading:
            read_file();
            break;
        case Step::Finding:
            find_assets(time_left);
            break;
        case Step::Waiting:
            if (m_assets.ready()) {
                m_step = Step::Finding;
            }
            break;
        case Step::Building:
            build(time_left);
            break;
        case Step::Done:
            break;
        }
        if (m_step == before || !time_left()) {
            break;
        }
    }
    if (done()) {
        // The entities hold what they use.
        m_assets = {};
        m_file = {};
        m_trial.reset();
    }
    return done();
}

void SceneLoad::read_file() {
    if (!m_file.done()) {
        return;
    }
    if (const auto file = m_file.result(); !file.has_value()) {
        fail(file.error());
        return;
    }
    m_scenes.note_prefabs(m_path, m_file.result().value()->prefabs);
    find_left_out();
    m_trial = std::make_unique<World>();
    if (core::Result<void> begun = begin(*m_trial, m_names, m_parts, false); !begun.has_value()) {
        fail(begun.error());
        return;
    }
    m_step = Step::Finding;
}

void SceneLoad::find_left_out() {
    if (!m_edits.leave_out) {
        return;
    }
    const core::Config& config = *m_file.result().value()->config;
    std::unordered_map<std::string, std::vector<std::string>> children;
    std::vector<std::string> out;
    for (const std::string_view name : config.tables_in("entities")) {
        if (const auto parent = config.get_string(std::format("entities.{}.parent", name))) {
            children[std::string(*parent)].emplace_back(name);
        }
        if (m_edits.leave_out(name)) {
            out.emplace_back(name);
        }
    }
    while (!out.empty()) {
        std::string name = std::move(out.back());
        out.pop_back();
        if (m_left_out.insert(name).second) {
            std::ranges::copy(children[name], std::back_inserter(out));
        }
    }
}

core::Result<void> SceneLoad::begin(World& world, SceneNames& names, std::vector<Part>& parts,
                                    bool edited) const {
    const core::Config& config = *m_file.result().value()->config;
    std::vector<std::string_view> entity_names = config.tables_in("entities");
    if (edited) {
        std::erase_if(entity_names, [this](std::string_view name) {
            return m_left_out.contains(std::string(name));
        });
    }
    names.clear();
    parts.clear();
    for (const std::string_view name : entity_names) {
        names.emplace(name, world.create_entity(name));
    }
    for (const std::string_view name : entity_names) {
        if (core::Result<void> linked =
                link_parent(config, name, world, names.at(std::string(name)), names);
            !linked.has_value()) {
            return linked;
        }
        for (const std::string_view component :
             config.tables_in(std::format("entities.{}", name))) {
            if (!edited || !m_parts_left_out.contains(std::format("{} {}", name, component))) {
                parts.push_back(Part{std::string(name), std::string(component)});
            }
        }
    }
    return {};
}

void SceneLoad::find_assets(const std::function<bool()>& time_left) {
    const core::Config& config = *m_file.result().value()->config;
    AssetManager& assets = m_scenes.m_assets;
    while (m_next < m_parts.size()) {
        const Part& part = m_parts[m_next];
        const std::size_t missed = m_assets.missed();
        assets.set_collecting(&m_assets);
        std::vector<std::string> needs;
        const core::Result<void> read =
            m_scenes.read_component(config, part.entity, part.component, *m_trial,
                                    m_names.at(part.entity), m_names, &needs);
        assets.set_collecting(nullptr);
        if (m_assets.missed() != missed) {
            // Whether it failed or made do without, it runs again with the asset.
            m_again.push_back(part);
        } else if (!read.has_value()) {
            fail(read.error());
            return;
        }
        for (std::string& needed : needs) {
            if (m_left_out.contains(needed)) {
                m_parts_left_out.insert(std::format("{} {}", part.entity, part.component));
            }
            m_needs[part.entity].push_back(std::move(needed));
        }
        ++m_next;
        if (!time_left()) {
            return;
        }
    }
    m_next = 0;
    if (!m_again.empty()) {
        // With fresh entities, as a reader may have given its entity half of the component.
        m_parts = std::exchange(m_again, {});
        std::vector<Part> all;
        m_trial = std::make_unique<World>();
        if (core::Result<void> begun = begin(*m_trial, m_names, all, false); !begun.has_value()) {
            fail(begun.error());
            return;
        }
        m_step = Step::Waiting;
        return;
    }
    m_trial.reset();
    if (core::Result<void> begun = begin(*m_world, m_names, m_parts, true); !begun.has_value()) {
        fail(begun.error());
        return;
    }
    m_parts = in_order(std::move(m_parts));
    m_entities.reserve(m_names.size());
    for (const auto& [name, entity] : m_names) {
        m_entities.push_back(entity);
    }
    m_step = Step::Building;
}

std::vector<SceneLoad::Part> SceneLoad::in_order(std::vector<Part> parts) const {
    const core::Config& config = *m_file.result().value()->config;
    std::unordered_map<std::string, std::vector<Part>> by_entity;
    for (Part& part : parts) {
        by_entity[part.entity].push_back(std::move(part));
    }

    std::vector<Part> ordered;
    std::unordered_set<std::string> reached;
    // Each entity to visit, and whether those it needs are done. Not recursive, as a chain can be
    // long.
    std::vector<std::pair<std::string, bool>> stack;
    for (const std::string_view first : config.tables_in("entities")) {
        stack.emplace_back(first, false);
        while (!stack.empty()) {
            auto [name, ready] = std::move(stack.back());
            stack.pop_back();
            if (ready) {
                if (m_names.contains(name)) {
                    std::ranges::move(by_entity[name], std::back_inserter(ordered));
                    ordered.push_back(Part{name, {}});
                }
                continue;
            }
            // Two that need each other come in any order.
            if (!reached.insert(name).second) {
                continue;
            }
            stack.emplace_back(name, true);
            if (const auto needs = m_needs.find(name); needs != m_needs.end()) {
                for (const std::string& needed : needs->second) {
                    stack.emplace_back(needed, false);
                }
            }
            if (const auto parent = config.get_string(std::format("entities.{}.parent", name))) {
                stack.emplace_back(*parent, false);
            }
        }
    }
    return ordered;
}

void SceneLoad::build(const std::function<bool()>& time_left) {
    const core::Config& config = *m_file.result().value()->config;
    while (m_next < m_parts.size()) {
        const Part& part = m_parts[m_next];
        const Entity entity = m_names.at(part.entity);
        // The game may have destroyed it since, such as with all it can see.
        if (!m_world->registry().valid(entity)) {
            ++m_next;
            continue;
        }
        if (part.component.empty()) {
            if (m_edits.finish) {
                m_edits.finish(entity, part.entity);
            }
        } else {
            if (const core::Result<void> read = m_scenes.read_component(
                    config, part.entity, part.component, *m_world, entity, m_names);
                !read.has_value()) {
                fail(read.error());
                return;
            }
        }
        ++m_next;
        // Only between entities, so that nothing sees half of one.
        if (m_next < m_parts.size() && m_parts[m_next].entity != part.entity && !time_left()) {
            return;
        }
    }
    // An entity drawn before the game next moves things is already in its place.
    m_world->update_transforms();
    m_step = Step::Done;
}

} // namespace dream::runtime
