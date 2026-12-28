#include "dream/core/module_registry.h"
#include "dream/vibration/vibration.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

using namespace dream;

namespace dream::modules {
core::Result<void> register_vibration_sdl3_haptic(core::ModuleRegistry& registry);
}

TEST_CASE("sdl3_haptic doesn't start on a computer, whatever controllers are plugged in") {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_vibration_sdl3_haptic(registry).has_value());
    const std::vector<std::string> listed{"sdl3_haptic"};
    const auto created =
        registry.create<vibration::Vibration>(listed, core::Config::parse("").value());
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().message.find("no vibrator") != std::string::npos);
}
