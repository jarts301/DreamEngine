// No panel: having no title, it gets no window, so an editor that lists it alone shows only the
// scene view and the toolbar.

#include "dream/core/module_registry.h"
#include "dream/editor_panel/editor_panel.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace editor_panel;

class NullPanel final : public EditorPanel {
public:
    std::string_view title() const override {
        return {};
    }
    void draw(debug_ui::DebugUi& /*ui*/, SceneModel& /*scene*/) override {}
};

core::Result<std::unique_ptr<EditorPanel>> create(const core::Config& /*config*/) {
    return std::unique_ptr<EditorPanel>{std::make_unique<NullPanel>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_editor_panel_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<EditorPanel>{.name = "null", .create = &create});
}

} // namespace dream::modules
