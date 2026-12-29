#pragma once

#include "dream/core/config.h"
#include "dream/core/fields.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/core/result.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/ecs.h"
#include "dream/runtime/virtual_file_system.h"
#include "dream/runtime/world.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dream::runtime {

// One component's table in a scene file. Each getter fails if the value has the wrong type, so a
// typo in a scene is reported instead of quietly using the fallback.
class ComponentData {
public:
    ComponentData(const core::Config& config, std::string prefix)
        : m_config(config), m_prefix(std::move(prefix)) {}

    [[nodiscard]] bool has(std::string_view key) const {
        return m_config.contains(full_key(key));
    }

    [[nodiscard]] core::Result<float> number(std::string_view key, float fallback) const;
    [[nodiscard]] core::Result<bool> flag(std::string_view key, bool fallback) const;
    [[nodiscard]] core::Result<core::Vec2> vec2(std::string_view key, core::Vec2 fallback) const;
    [[nodiscard]] core::Result<core::Vec3> vec3(std::string_view key, core::Vec3 fallback) const;

    // The value must be present.
    [[nodiscard]] core::Result<std::string> text(std::string_view key) const;

    // The same, with a fallback for when it is absent.
    [[nodiscard]] core::Result<std::string> text(std::string_view key,
                                                 std::string_view fallback) const;

    // A list of strings, or of numbers, which may be empty. Fails if the value isn't one.
    [[nodiscard]] core::Result<std::vector<std::string>> strings(std::string_view key) const;
    [[nodiscard]] core::Result<std::vector<float>> numbers(std::string_view key) const;

    // The tables inside this one, by name, such as each clip of [entities.hero.animator.clips].
    [[nodiscard]] std::vector<std::string> tables() const;
    // The settings directly in this table, by name.
    [[nodiscard]] std::vector<std::string> keys() const;
    // A table inside this one, read the same way.
    [[nodiscard]] ComponentData child(std::string_view key) const {
        return ComponentData(m_config, full_key(key));
    }

    // Fails if the table has a setting or a table inside it not in `known`, which is usually a
    // typo.
    [[nodiscard]] core::Result<void>
    check_keys(std::initializer_list<std::string_view> known) const;

private:
    [[nodiscard]] std::string full_key(std::string_view key) const;

    const core::Config& m_config;
    std::string m_prefix;
};

// A mistake in a scene file, such as a setting out of range.
[[nodiscard]] core::Error scene_error(std::string message);

// A rotation as scene files write it: degrees around X, Y and Z, applied Y, then X, then Z.
[[nodiscard]] core::Quat quat_from_euler_degrees(core::Vec3 degrees);
// The degrees that quat_from_euler_degrees gives `rotation` back from, with X from -90 to 90. Of
// the many when X is -90 or 90, the ones with no turn around Z.
[[nodiscard]] core::Vec3 euler_degrees_from_quat(core::Quat rotation);

// Reads a component's settings in turn, keeping the first error, so a component reader can list
// them all and check once. Each value keeps what it holds when its setting is absent.
//
//     SettingReader read(context.data);
//     read.number("speed", mover.speed);
//     read.flag("loop", mover.loop);
//     if (auto done = read.result(); !done.has_value()) {
//         return done;
//     }
class SettingReader {
public:
    explicit SettingReader(const ComponentData& data) : m_data(data) {}

    // A value read some other way, such as with one of ComponentData's getters. `read` isn't
    // called once a setting has failed.
    template <typename Value, typename Read> void take(Read&& read, Value& into) {
        if (m_failed.has_value()) {
            return;
        }
        auto result = std::forward<Read>(read)();
        if (!result.has_value()) {
            m_failed = result.error();
            return;
        }
        into = std::move(result).value();
    }

    void number(std::string_view key, float& into) {
        take([&] { return m_data.number(key, into); }, into);
    }
    void flag(std::string_view key, bool& into) {
        take([&] { return m_data.flag(key, into); }, into);
    }
    void vec2(std::string_view key, core::Vec2& into) {
        take([&] { return m_data.vec2(key, into); }, into);
    }
    void vec3(std::string_view key, core::Vec3& into) {
        take([&] { return m_data.vec3(key, into); }, into);
    }
    void text(std::string_view key, std::string& into) {
        take([&] { return m_data.text(key, into); }, into);
    }
    // An angle in degrees, as radians, set only when the setting is present.
    void angle(std::string_view key, std::optional<float>& into);
    // A whole number, 0 or more, up to 2^24, which a float holds exactly.
    void whole(std::string_view key, std::uint32_t& into);
    // A whole number from -10^6 to 10^6.
    void integer(std::string_view key, std::int32_t& into);

    // Fails with a scene_error, unless a setting already has.
    void fail(std::string message);

    [[nodiscard]] bool failed() const noexcept {
        return m_failed.has_value();
    }
    [[nodiscard]] const ComponentData& data() const noexcept {
        return m_data;
    }
    [[nodiscard]] core::Result<void> result() const {
        if (m_failed.has_value()) {
            return *m_failed;
        }
        return {};
    }

private:
    const ComponentData& m_data;
    std::optional<core::Error> m_failed;
};

// The entities of one scene file, by name.
using SceneNames = std::unordered_map<std::string, Entity>;

// By entity and component, the scene's entities that it names, such as a joint's other body.
using SceneReferences = std::map<std::string, std::map<std::string, std::vector<std::string>>>;

struct ComponentContext {
    World& world;
    Entity entity;
    const ComponentData& data;
    AssetManager& assets;
    // Set by the SceneLoader: see find.
    const SceneNames* names = nullptr;
    std::vector<std::string>* needs = nullptr;
    // The prefab's copy that the entity is in (ADR 0175), such as "street/lamp_1", or empty.
    std::string_view inside{};

    // The entity that a setting names: from the same prefab, then the scene's own, before others in
    // the world, which may hold several scenes. k_no_entity without one.
    [[nodiscard]] Entity find(std::string_view name) const;
};

using ComponentReader = std::function<core::Result<void>(ComponentContext&)>;

class SceneLoader;

// What a game changes of a scene as it loads, such as what its player did there before (ADR 0173).
// Both are optional.
struct SceneEdits {
    // Whether to leave an entity out, by its name. Its children go with it, and so do the
    // components of others that name it with ComponentContext::find, such as a joint to it.
    std::function<bool(std::string_view name)> leave_out;
    // Called with each entity once its components are read, before the game sees it.
    std::function<void(Entity entity, std::string_view name)> finish;
};

// A scene on its way into a world, from SceneLoader::load_in_background (ADR 0170). It reads the
// file and the assets it names on loading threads, then builds its entities, a few each frame.
// Letting go of it before it is done takes away those it has built.
//
// To find the assets, it runs the scene's component readers against a world of its own first, so a
// reader may run several times, and must do nothing but fill in the entity it is given. Other
// systems, such as physics, see only whole entities, each after its parent and those its readers
// asked ComponentContext::find for.
class SceneLoad {
public:
    ~SceneLoad();
    SceneLoad(const SceneLoad&) = delete;
    SceneLoad& operator=(const SceneLoad&) = delete;

    // Goes on for about `seconds`, and at least one step. Call it each frame until it returns
    // true: then the scene is there, or error() says why not.
    bool update(double seconds);

    [[nodiscard]] bool done() const noexcept {
        return m_step == Step::Done;
    }
    [[nodiscard]] const std::optional<core::Error>& error() const noexcept {
        return m_error;
    }
    // Those built so far, in no particular order. A game may have destroyed some since.
    [[nodiscard]] const std::vector<Entity>& entities() const noexcept {
        return m_entities;
    }
    // Once done, the world it made, unless it was given one.
    [[nodiscard]] std::unique_ptr<World> take_world() {
        return std::move(m_own_world);
    }

private:
    friend class SceneLoader;

    enum class Step : std::uint8_t { Reading, Finding, Waiting, Building, Done };

    // One component of the file.
    struct Part {
        std::string entity;
        // Empty at the end of an entity's.
        std::string component;
    };
    struct File;

    SceneLoad(SceneLoader& scenes, std::string path, World* into, SceneEdits edits);

    void read_file();
    // Finds the entities to leave out.
    void find_left_out();
    // Creates the scene's entities, and lists its components. With `edited`, without those left
    // out.
    [[nodiscard]] core::Result<void> begin(World& world, SceneNames& names,
                                           std::vector<Part>& parts, bool edited) const;
    void find_assets(const std::function<bool()>& time_left);
    // Puts each entity's parts together, after those of the entities it needs.
    [[nodiscard]] std::vector<Part> in_order(std::vector<Part> parts) const;
    void build(const std::function<bool()>& time_left);
    void fail(core::Error error);
    void remove_entities();

    SceneLoader& m_scenes;
    std::string m_path;
    Step m_step = Step::Reading;
    PendingAsset<File> m_file;
    // Where the readers run to find the assets.
    std::unique_ptr<World> m_trial;
    SceneNames m_names;
    std::vector<Part> m_parts;
    // The readers to run again, once their assets are here.
    std::vector<Part> m_again;
    // By entity, the others it needs whole before it.
    std::unordered_map<std::string, std::vector<std::string>> m_needs;
    SceneEdits m_edits;
    std::unordered_set<std::string> m_left_out;
    // The components that name one left out: the entity's name, a space and the component's.
    std::unordered_set<std::string> m_parts_left_out;
    std::size_t m_next = 0;
    AssetCollection m_assets;

    std::unique_ptr<World> m_own_world;
    World* m_world = nullptr;
    std::weak_ptr<const void> m_world_lifetime;
    std::vector<Entity> m_entities;
    std::optional<core::Error> m_error;
};

// Builds a World from a TOML scene file:
//
//     [entities.wheel]
//     parent = "car"                # Optional.
//
//     [entities.wheel.transform]
//     position = [1.0, 0.0, 2.0]
//     rotation = [0.0, 90.0, 0.0]   # Degrees around X, Y and Z, applied Y, then X, then Z.
//     scale = [1.0, 1.0, 1.0]
//
//     [entities.wheel.spin]         # A component the game registered as "spin".
//     speed = 2.0
//
// An entity may be a copy of a prefab, a group of entities in a file of its own: see prefab.h.
//
// "transform" is built in. A scene fails to load as a whole, leaving nothing half-built, if it has
// a component nobody registered or any other mistake.
//
// A component may describe its fields when it is registered, for tools such as the editor, which
// show its settings with the right controls (ADR 0046).
class SceneLoader {
public:
    SceneLoader(VirtualFileSystem& files, AssetManager& assets);

    SceneLoader(const SceneLoader&) = delete;
    SceneLoader& operator=(const SceneLoader&) = delete;

    void register_component(std::string name, ComponentReader reader,
                            std::vector<core::FieldInfo> fields = {});

    // Every registered component, by name, with the fields it described, if any.
    [[nodiscard]] std::vector<core::ComponentInfo> components() const;
    // Null when no such component is registered.
    [[nodiscard]] const core::ComponentInfo* component(std::string_view name) const;

    // Whether a component nobody registered is skipped rather than failing the scene, as the
    // editor needs for a game's own components. Off by default.
    void set_skip_unknown_components(bool skip) noexcept {
        m_skip_unknown = skip;
    }

    // The scene files loaded so far that have changed since, or whose prefabs have, each once, for
    // hot reload; the App publishes them as ScenesChanged.
    [[nodiscard]] std::vector<std::string> changed_scenes();

    // `path` is a virtual path such as "assets:/scenes/level1.toml".
    [[nodiscard]] core::Result<std::unique_ptr<World>> load(std::string_view path);

    // Loads it without holding up the game, into `into`, which other scenes may be in, or into a
    // world of its own (ADR 0170). A game calls the result's update() each frame.
    [[nodiscard]] std::unique_ptr<SceneLoad>
    load_in_background(std::string_view path, World* into = nullptr, SceneEdits edits = {});

    // The same from scene text already in memory.
    [[nodiscard]] core::Result<std::unique_ptr<World>> parse(std::string_view text);

    // The two halves of parse, for tools such as the editor, which look at what the text makes.
    struct ParsedScene {
        // With the entities of its prefabs in place.
        core::Config config;
        // The paths of the prefabs it uses, directly or through others.
        std::vector<std::string> prefabs;
    };
    [[nodiscard]] core::Result<ParsedScene> parse_text(std::string_view text) const;
    [[nodiscard]] core::Result<std::unique_ptr<World>> build(const core::Config& scene,
                                                             SceneReferences* references = nullptr);

private:
    friend class SceneLoad;

    // A file that a scene came from, with its version when it was loaded.
    struct Loaded {
        std::int64_t version = 0;
        std::map<std::string, std::int64_t> prefabs;
    };
    // Remembers which prefabs a scene uses, so it counts as changed when they do.
    void note_prefabs(std::string_view path, const std::vector<std::string>& prefabs);

    // Runs the reader of a component of `entity`.
    [[nodiscard]] core::Result<void> read_component(const core::Config& config,
                                                    std::string_view entity_name,
                                                    std::string_view component, World& world,
                                                    Entity entity, const SceneNames& names,
                                                    std::vector<std::string>* needs = nullptr);

    VirtualFileSystem& m_files;
    AssetManager& m_assets;
    struct Registered {
        ComponentReader reader;
        core::ComponentInfo info;
    };
    std::map<std::string, Registered, std::less<>> m_readers;
    std::map<std::string, Loaded, std::less<>> m_loaded;
    bool m_skip_unknown = false;
};

// Published on the App's event bus when hot reload finds scene files the SceneLoader loaded have
// changed, so a game can load them again (ADR 0046).
struct ScenesChanged {
    std::vector<std::string> paths;
};

} // namespace dream::runtime
