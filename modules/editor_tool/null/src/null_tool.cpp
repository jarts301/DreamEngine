// No tool in the scene view: a click only selects, and entities move by their numbers.

#include "dream/core/module_registry.h"
#include "dream/editor_tool/editor_tool.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace editor_tool;

class NullTool final : public EditorTool {
public:
    bool update(const Frame& /*frame*/, ToolScene& /*scene*/) override {
        return false;
    }
    bool command(std::string_view /*name*/, ToolScene& /*scene*/) override {
        return false;
    }
    void draw_options(debug_ui::DebugUi& /*ui*/) override {}
};

core::Result<std::unique_ptr<EditorTool>> create(const core::Config& /*config*/) {
    return std::unique_ptr<EditorTool>{std::make_unique<NullTool>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_editor_tool_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<EditorTool>{.name = "null", .create = &create});
}

} // namespace dream::modules
