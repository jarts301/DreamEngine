#pragma once

#include "dream/core/config.h"
#include "dream/core/fields.h"
#include "dream/core/result.h"
#include "dream/debug_ui/debug_ui.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dream::editor_panel {

// The editor's panels (ADR 0046), such as its entity tree and its inspector, as modules a project
// lists, all of them, in order:
//
//     [modules.windows]
//     editor_panel = ["hierarchy", "inspector"]
//
// Each draws one window with the debug interface's widgets, and sees and changes the scene being
// edited through SceneModel, by the names its scene file gives entities. A project can add panels
// of its own the same way.

// The scene being edited, as a panel sees it. Every change is made to the scene file's text, which
// the editor saves, and the world in the scene view is built again from it.
class SceneModel {
public:
    virtual ~SceneModel() = default;

    // The entities, in the scene file's order.
    [[nodiscard]] virtual std::vector<std::string> entities() const = 0;
    // Empty for none.
    [[nodiscard]] virtual std::string parent(std::string_view entity) const = 0;
    [[nodiscard]] virtual std::vector<std::string> components(std::string_view entity) const = 0;
    // The component's settings, in the file's order. Those in tables inside it have dotted
    // names, such as an animator's "clips.walk.fps".
    [[nodiscard]] virtual std::vector<std::string> settings(std::string_view entity,
                                                            std::string_view component) const = 0;
    [[nodiscard]] virtual std::optional<core::ConfigValue>
    setting(std::string_view entity, std::string_view component, std::string_view key) const = 0;

    virtual void set_setting(std::string_view entity, std::string_view component,
                             std::string_view key, core::ConfigValue value) = 0;
    virtual void remove_setting(std::string_view entity, std::string_view component,
                                std::string_view key) = 0;
    virtual void add_component(std::string_view entity, std::string_view component) = 0;
    virtual void remove_component(std::string_view entity, std::string_view component) = 0;

    // Adds an entity named `name`, or `name` and a number when that is taken, and selects it.
    virtual std::string add_entity(std::string_view name) = 0;
    // Its children move to its parent.
    virtual void remove_entity(std::string_view entity) = 0;
    [[nodiscard]] virtual core::Result<void> rename_entity(std::string_view from,
                                                           std::string_view to) = 0;
    // An empty `parent` removes it.
    [[nodiscard]] virtual core::Result<void> set_parent(std::string_view entity,
                                                        std::string_view parent) = 0;

    // The components the program registered, with the fields each described.
    [[nodiscard]] virtual std::vector<core::ComponentInfo> component_types() const = 0;
    // Null for a component the program doesn't know, such as a game's own.
    [[nodiscard]] virtual const core::ComponentInfo*
    component_type(std::string_view component) const = 0;

    // Empty when nothing is selected. Of several, the one selected last.
    [[nodiscard]] virtual std::string selected() const = 0;
    virtual void select(std::string_view entity) = 0;

    // Why the world couldn't be built from the scene as it is, or empty. The scene keeps the
    // change, so the next one can fix it.
    [[nodiscard]] virtual std::string problem() const = 0;

    // The rest has defaults that do nothing, for a model without them.

    // All that is selected, in the order it was, so selected() is the last (ADR 0176).
    [[nodiscard]] virtual std::vector<std::string> selection() const {
        const std::string one = selected();
        return one.empty() ? std::vector<std::string>{} : std::vector<std::string>{one};
    }
    // Copies the selected entities, with those inside them, beside themselves, and selects the
    // copies.
    virtual void duplicate_selected() {}
    virtual void remove_selected() {
        remove_entity(selected());
    }

    // Prefabs (ADR 0175). A copy's entities are among entities(), named "lamp_1/bulb". Changing
    // one's settings changes them for that copy alone; removing the setting takes the prefab's
    // again.

    // The project's, as virtual paths such as "assets:/prefabs/lamp.toml".
    [[nodiscard]] virtual std::vector<std::string> prefabs() const {
        return {};
    }
    // The prefab that an entity is a copy of, or empty.
    [[nodiscard]] virtual std::string prefab(std::string_view /*entity*/) const {
        return {};
    }
    // Whether the scene changes this setting of a prefab's entity for its copy.
    [[nodiscard]] virtual bool overridden(std::string_view /*entity*/,
                                          std::string_view /*component*/,
                                          std::string_view /*key*/) const {
        return false;
    }
    // Puts a copy where the view looks, and selects it.
    [[nodiscard]] virtual core::Result<void> add_prefab(std::string_view /*path*/) {
        return core::Error{core::ErrorCode::InvalidArgument, "This scene has no prefabs"};
    }
    // Moves the selected entities to a new prefab of the project, with a copy of it in their
    // place.
    [[nodiscard]] virtual core::Result<void> make_prefab(std::string_view /*name*/) {
        return core::Error{core::ErrorCode::InvalidArgument, "This scene has no prefabs"};
    }
    // Opens the prefab's own file in place of the scene. Fails while the scene has unsaved
    // changes.
    [[nodiscard]] virtual core::Result<void> edit_prefab(std::string_view /*path*/) {
        return core::Error{core::ErrorCode::InvalidArgument, "This scene has no prefabs"};
    }
};

// Whether an entity comes from a prefab, in the copy named before the "/".
[[nodiscard]] inline bool in_prefab(std::string_view entity) noexcept {
    return entity.find('/') != std::string_view::npos;
}

class EditorPanel {
public:
    static constexpr std::string_view k_module_interface = "editor_panel";

    enum class Side { Left, Right };

    virtual ~EditorPanel() = default;

    // The window's title. A panel without one gets no window, and isn't drawn.
    [[nodiscard]] virtual std::string_view title() const = 0;
    // Where the editor places the window the first time it opens.
    [[nodiscard]] virtual Side side() const {
        return Side::Left;
    }

    // Draws the window's contents: the editor opens and closes the window around it.
    virtual void draw(debug_ui::DebugUi& ui, SceneModel& scene) = 0;
};

} // namespace dream::editor_panel
