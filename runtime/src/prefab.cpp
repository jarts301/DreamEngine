#include "dream/runtime/prefab.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <map>
#include <utility>

namespace dream::runtime {
namespace {

// More than any scene has, and few enough that files using each other many times over fail rather
// than fill the memory.
constexpr std::size_t k_most_entities = 1U << 17U;

core::Error prefab_error(std::string message) {
    return core::Error{core::ErrorCode::ParseError, std::move(message)};
}

class Expander {
public:
    Expander(const PrefabReader& read, std::vector<std::string>& used)
        : m_read(read), m_used(used) {}

    core::Result<core::Config> expand(const core::Config& scene) {
        core::Config whole;
        for (const std::string_view name : scene.tables_in("entities")) {
            const std::string at = std::format("entities.{}", name);
            core::Result<void> added = scene.contains(at + ".prefab")
                                           ? add_copy(whole, scene, name, at)
                                           : add(whole, at, scene, at);
            if (!added.has_value()) {
                return added.error();
            }
        }
        return whole;
    }

private:
    core::Result<void> add(core::Config& whole, const std::string& at, const core::Config& from,
                           const std::string& from_at) {
        if (whole.has_table(at)) {
            return prefab_error(
                std::format("Two entities are named '{}'", at.substr(at.find('.') + 1)));
        }
        if (++m_entities > k_most_entities) {
            return prefab_error(std::format("Prefabs make more than {} entities", k_most_entities));
        }
        whole.merge_into(at, from, from_at);
        return {};
    }

    core::Result<void> add_copy(core::Config& whole, const core::Config& scene,
                                std::string_view name, const std::string& at) {
        const auto path = scene.get_string(at + ".prefab");
        if (!path.has_value()) {
            return prefab_error(std::format("Entity '{}': 'prefab' must be a string", name));
        }
        const auto prefab = expanded(std::string(*path));
        if (!prefab.has_value()) {
            return core::Error{
                prefab.error().code,
                std::format("Entity '{}': prefab '{}': {}", name, *path, prefab.error().message)};
        }

        // The entity itself, with all that is its own.
        core::Config own;
        for (const std::string_view key : scene.keys_in(at)) {
            if (key != "prefab") {
                own.set(std::format("entity.{}", key), *scene.value(std::format("{}.{}", at, key)));
            }
        }
        for (const std::string_view table : scene.tables_in(at)) {
            if (table != "overrides") {
                own.merge_into(std::format("entity.{}", table), scene,
                               std::format("{}.{}", at, table));
            }
        }
        if (core::Result<void> added = add(whole, at, own, "entity"); !added.has_value()) {
            return added;
        }

        const core::Config& inside = *prefab.value();
        for (const std::string_view part : inside.tables_in("entities")) {
            const std::string from = std::format("entities.{}", part);
            const std::string to = std::format("{}{}{}", at, k_prefab_separator, part);
            if (core::Result<void> added = add(whole, to, inside, from); !added.has_value()) {
                return added;
            }
            // Those at the prefab's top are inside the copy.
            const std::string parent_key = from + ".parent";
            if (const auto parent = inside.get_string(parent_key)) {
                whole.set(to + ".parent", std::format("{}{}{}", name, k_prefab_separator, *parent));
            } else if (!inside.contains(parent_key)) {
                whole.set(to + ".parent", std::string(name));
            }
        }
        return add_overrides(whole, scene, name, at, *path, inside);
    }

    static core::Result<void> add_overrides(core::Config& whole, const core::Config& scene,
                                            std::string_view name, const std::string& at,
                                            std::string_view path, const core::Config& inside) {
        const std::string overrides = at + ".overrides";
        if (!scene.keys_in(overrides).empty()) {
            return prefab_error(std::format("Entity '{}': 'overrides' holds a table for each "
                                            "entity of the prefab, not settings",
                                            name));
        }
        for (const std::string_view part : scene.tables_in(overrides)) {
            if (!inside.has_table(std::format("entities.{}", part))) {
                return prefab_error(std::format("Entity '{}': overrides '{}', which prefab '{}' "
                                                "doesn't have",
                                                name, part, path));
            }
            const std::string from = std::format("{}.{}", overrides, part);
            if (!scene.keys_in(from).empty()) {
                return prefab_error(std::format("Entity '{}': overrides of '{}' must be inside its "
                                                "components' tables",
                                                name, part));
            }
            whole.merge_into(std::format("{}{}{}", at, k_prefab_separator, part), scene, from);
        }
        return {};
    }

    core::Result<std::shared_ptr<const core::Config>> expanded(const std::string& path) {
        if (const auto found = m_expanded.find(path); found != m_expanded.end()) {
            return found->second;
        }
        if (std::ranges::find(m_reading, path) != m_reading.end()) {
            return prefab_error("it uses itself");
        }
        if (std::ranges::find(m_used, path) == m_used.end()) {
            m_used.push_back(path);
        }
        const auto file = m_read(path);
        if (!file.has_value()) {
            return file.error();
        }
        m_reading.push_back(path);
        core::Result<core::Config> whole = expand(*file.value());
        m_reading.pop_back();
        if (!whole.has_value()) {
            return whole.error();
        }
        auto kept = std::make_shared<const core::Config>(std::move(whole).value());
        m_expanded.emplace(path, kept);
        return kept;
    }

    const PrefabReader& m_read;
    std::vector<std::string>& m_used;
    std::map<std::string, std::shared_ptr<const core::Config>> m_expanded;
    // Those being expanded, each inside the one before.
    std::vector<std::string> m_reading;
    std::size_t m_entities = 0;
};

} // namespace

bool has_prefabs(const core::Config& scene) {
    return std::ranges::any_of(scene.tables_in("entities"), [&](std::string_view name) {
        return scene.contains(std::format("entities.{}.prefab", name));
    });
}

core::Result<core::Config> expand_prefabs(const core::Config& scene, const PrefabReader& read,
                                          std::vector<std::string>& used) {
    return Expander(read, used).expand(scene);
}

} // namespace dream::runtime
