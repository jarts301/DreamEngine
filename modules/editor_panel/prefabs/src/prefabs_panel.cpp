// The editor's prefabs (ADR 0175): the project's, to put in the scene or to open, and a way to make
// one from the selected entities.

#include "dream/core/module_registry.h"
#include "dream/editor_panel/editor_panel.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
namespace {

using namespace editor_panel;

// "assets:/prefabs/street/lamp.toml" as "street/lamp".
std::string short_name(std::string_view path) {
    for (const std::string_view start : {"assets:/", "prefabs/"}) {
        if (path.starts_with(start)) {
            path.remove_prefix(start.size());
        }
    }
    if (path.ends_with(".toml")) {
        path.remove_suffix(5);
    }
    return std::string(path);
}

class PrefabsPanel final : public EditorPanel {
public:
    std::string_view title() const override {
        return "Prefabs";
    }

    void draw(debug_ui::DebugUi& ui, SceneModel& scene) override {
        if (!scene.selected().empty() && !in_prefab(scene.selected())) {
            ui.input_text("Name##prefab", m_name);
            if (ui.button("Make a prefab##prefab")) {
                show(scene.make_prefab(m_name));
            }
            ui.tooltip("Moves the selected entities to a file of their own, with a copy of it in "
                       "their place");
        } else {
            ui.text_disabled("Select entities to make a prefab of them");
        }
        if (!m_message.empty()) {
            ui.text_disabled(m_message);
        }
        ui.separator();

        const std::vector<std::string> prefabs = scene.prefabs();
        if (prefabs.empty()) {
            ui.text_disabled("No prefabs yet, in the assets' prefabs folder");
            return;
        }
        if (std::ranges::find(prefabs, m_chosen) != prefabs.end()) {
            if (ui.button("Add to the scene##prefab")) {
                show(scene.add_prefab(m_chosen));
            }
            ui.tooltip("Puts a copy where the view looks");
            ui.same_line();
            if (ui.button("Open##prefab")) {
                show(scene.edit_prefab(m_chosen));
                return;
            }
            ui.tooltip("Edits the prefab itself, for every copy of it");
        }
        for (const std::string& path : prefabs) {
            if (ui.selectable(short_name(path) + "##" + path, path == m_chosen)) {
                m_chosen = path;
            }
        }
    }

private:
    void show(const core::Result<void>& done) {
        m_message = done.has_value() ? std::string() : done.error().message;
    }

    std::string m_name = "prefab";
    std::string m_chosen;
    std::string m_message;
};

core::Result<std::unique_ptr<EditorPanel>> create(const core::Config& /*config*/) {
    return std::unique_ptr<EditorPanel>{std::make_unique<PrefabsPanel>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_editor_panel_prefabs(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<EditorPanel>{.name = "prefabs", .create = &create});
}

} // namespace dream::modules
