#include "dream/core/module_registry.h"
#include "fake_editor.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_editor_panel_prefabs(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::editor_panel;
using namespace dream::editor_panel::tests;

namespace {

std::unique_ptr<EditorPanel> make_panel() {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_editor_panel_prefabs(registry).has_value());
    const std::vector<std::string> names{"prefabs"};
    auto created = registry.create<EditorPanel>(names, core::Config::parse("").value());
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

} // namespace

TEST_CASE("The prefabs panel makes prefabs of what is selected") {
    const std::unique_ptr<EditorPanel> panel = make_panel();
    CHECK(panel->title() == "Prefabs");
    FakeScene scene;
    scene.scene = {{"crate", "", {}}, {"lamp", "", {}}, {"lamp/bulb", "lamp", {}}};
    FakeUi none;
    panel->draw(none, scene);
    CHECK_FALSE(none.showed("Make a prefab##prefab"));
    // Part of a prefab can't become another.
    scene.select("lamp/bulb");
    FakeUi part;
    panel->draw(part, scene);
    CHECK_FALSE(part.showed("Make a prefab##prefab"));

    scene.select("crate");
    FakeUi ui;
    ui.typed["Name##prefab"] = "taken";
    ui.clicks.insert("Make a prefab##prefab");
    panel->draw(ui, scene);
    CHECK(scene.asked == std::vector<std::string>{"make taken"});
    CHECK(ui.showed("There is already one"));
    FakeUi again;
    again.typed["Name##prefab"] = "box";
    again.clicks.insert("Make a prefab##prefab");
    panel->draw(again, scene);
    CHECK(scene.asked.back() == "make box");
    CHECK_FALSE(again.showed("There is already one"));
}

TEST_CASE("The prefabs panel adds and opens the chosen one") {
    const std::unique_ptr<EditorPanel> panel = make_panel();
    FakeScene scene;
    scene.files = {"assets:/prefabs/box.toml", "assets:/prefabs/street/lamp.toml"};
    FakeUi ui;
    ui.clicks.insert("street/lamp##assets:/prefabs/street/lamp.toml");
    panel->draw(ui, scene);
    CHECK_FALSE(ui.showed("Open##prefab"));
    FakeUi add;
    add.clicks.insert("Add to the scene##prefab");
    panel->draw(add, scene);
    FakeUi open;
    open.clicks.insert("Open##prefab");
    panel->draw(open, scene);
    CHECK(scene.asked == std::vector<std::string>{"add assets:/prefabs/street/lamp.toml",
                                                  "edit assets:/prefabs/street/lamp.toml"});
}
