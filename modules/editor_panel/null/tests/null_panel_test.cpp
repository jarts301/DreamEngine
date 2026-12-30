#include "dream/core/module_registry.h"
#include "fake_editor.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_editor_panel_null(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::editor_panel;
using namespace dream::editor_panel::tests;

TEST_CASE("The null panel has no title, so no window, and draws nothing") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_editor_panel_null(registry).has_value());
    const std::vector<std::string> names{"null"};
    auto created = registry.create<EditorPanel>(names, core::Config::parse("").value());
    REQUIRE(created.has_value());
    CHECK(created.value().instance->title().empty());
    FakeScene scene;
    scene.scene = {{"camera", "", {}}};
    FakeUi ui;
    created.value().instance->draw(ui, scene);
    CHECK(ui.shown.empty());
}
