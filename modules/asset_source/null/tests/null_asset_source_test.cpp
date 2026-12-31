#include "dream/asset_source/asset_source.h"
#include "dream/core/module_registry.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_asset_source_null(core::ModuleRegistry& registry);
}

using namespace dream;
using dream::runtime::tests::FakePlatform;
using dream::runtime::tests::FakeState;

TEST_CASE("The null asset source reads nothing, though the platform has the file") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_asset_source_null(registry).has_value());
    const std::vector<std::string> names{"null"};
    auto created =
        registry.create<asset_source::AssetSource>(names, core::Config::parse("").value());
    REQUIRE(created.has_value());
    asset_source::AssetSource& source = *created.value().instance;

    FakeState state;
    FakePlatform platform{state};
    state.assets["models/crate.glb"] = {std::byte{1}};
    const core::AssetDatabase database;
    REQUIRE(source.initialize(platform, database).has_value());
    const auto read = source.read("models/crate.glb");
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error().code == core::ErrorCode::NotFound);
    CHECK(read.error().message.find("models/crate.glb") != std::string::npos);
    CHECK_FALSE(source.version("models/crate.glb").has_value());

    // A game that mounts its bundles goes on.
    CHECK(source.mount("forest").has_value());
    CHECK(source.mounted("forest"));
    source.unmount("forest");
}
