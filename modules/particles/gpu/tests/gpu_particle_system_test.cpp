#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/particles/particles.h"
#include "dream/rhi/rhi.h"

#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_rhi_null(core::ModuleRegistry& registry);
[[nodiscard]] core::Result<void> register_particles_gpu(core::ModuleRegistry& registry);
} // namespace dream::modules

using namespace dream;
using namespace dream::particles;

namespace {

constexpr platform::SurfaceSize k_size{64, 64};

template <typename Interface> std::unique_ptr<Interface> make(std::string_view name) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_rhi_null(registry).has_value());
    REQUIRE(modules::register_particles_gpu(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<Interface>(std::vector<std::string>{std::string(name)}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

// Gives any shader as a few bytes, which the null device takes.
core::Result<std::vector<std::byte>> any_shader(std::string_view path) {
    if (path.find("particles_simulate_compute.comp") == std::string_view::npos) {
        return core::Error{core::ErrorCode::NotFound, std::string(path)};
    }
    return std::vector<std::byte>(4);
}

struct Fixture {
    std::unique_ptr<rhi::Device> device = make<rhi::Device>("null");
    std::unique_ptr<ParticleSystem> system = make<ParticleSystem>("gpu");

    Fixture() {
        REQUIRE(device->attach_surface({}, k_size).has_value());
        REQUIRE(system->attach(*device, &any_shader).has_value());
    }

    // Records the emitter's work into a frame, as the renderer's gathering does.
    GpuParticles record(EmitterHandle emitter) {
        rhi::CommandList* const commands = device->begin_frame().value();
        REQUIRE(commands != nullptr);
        const GpuParticles drawn = system->record(emitter, *commands);
        commands->begin_render_pass(rhi::ClearColor{});
        commands->end_render_pass();
        REQUIRE(device->end_frame().has_value());
        return drawn;
    }
};

} // namespace

TEST_CASE("The gpu particle module needs a graphics device that runs compute shaders") {
    const auto system = make<ParticleSystem>("gpu");
    CHECK(system->on_gpu());
    // Without a device, no emitters.
    CHECK_FALSE(system->create_emitter(EmitterDesc{}).has_value());
    // Without its shader, no device.
    const auto device = make<rhi::Device>("null");
    const auto missing = [](std::string_view path) -> core::Result<std::vector<std::byte>> {
        return core::Error{core::ErrorCode::NotFound, std::string(path)};
    };
    CHECK_FALSE(system->attach(*device, missing).has_value());
}

TEST_CASE_FIXTURE(Fixture, "The gpu particle module draws every slot of an emitter") {
    const EmitterHandle emitter =
        system->create_emitter(EmitterDesc{.rate = 100.0f, .max_particles = 500}).value();
    system->update(emitter, core::Mat4{}, 0.1f, true);
    const GpuParticles drawn = record(emitter);
    CHECK(drawn.instances.is_valid());
    CHECK(drawn.count == 500);
    // Its particles live on the GPU, so the CPU has none to give.
    CHECK(system->particles(emitter).empty());
    system->destroy_emitter(emitter);
}

TEST_CASE_FIXTURE(Fixture, "The gpu particle module refuses broken settings") {
    CHECK_FALSE(system->create_emitter(EmitterDesc{.trail_seconds = 0.5f, .trail_points = 1})
                    .has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.trail_seconds = 0.5f, .trail_points = 33})
                    .has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.max_particles = 0}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.lifetime = {2.0f, 1.0f}}).has_value());
}

TEST_CASE_FIXTURE(Fixture, "The gpu particle module keeps trails on the GPU") {
    const EmitterHandle without =
        system->create_emitter(EmitterDesc{.rate = 100.0f, .max_particles = 64}).value();
    const EmitterHandle with = system
                                   ->create_emitter(EmitterDesc{.rate = 100.0f,
                                                                .max_particles = 64,
                                                                .trail_seconds = 0.3f,
                                                                .trail_points = 6})
                                   .value();
    system->update(without, core::Mat4{}, 0.1f, true);
    system->update(with, core::Mat4{}, 0.1f, true);
    const GpuParticles plain = record(without);
    CHECK_FALSE(plain.trails.is_valid());
    CHECK(plain.trail_points == 0);
    const GpuParticles trailed = record(with);
    CHECK(trailed.trails.is_valid());
    CHECK(trailed.trail_points == 6);
    CHECK(trailed.count == 64);
    // None to read on the CPU.
    CHECK(system->trail_points(with).empty());
    CHECK(system->trail_lengths(with).empty());
    system->destroy_emitter(without);
    system->destroy_emitter(with);
}

TEST_CASE_FIXTURE(Fixture, "A one-off gpu emitter finishes after its longest lifetime") {
    const EmitterHandle emitter = system->create_emitter(EmitterDesc{.burst = 20,
                                                                     .loop = false,
                                                                     .max_particles = 64,
                                                                     .lifetime = {0.5f, 1.0f}})
                                      .value();
    system->update(emitter, core::Mat4{}, 0.1f, true);
    CHECK_FALSE(system->finished(emitter));
    record(emitter);
    system->update(emitter, core::Mat4{}, 0.5f, true);
    CHECK_FALSE(system->finished(emitter));
    system->update(emitter, core::Mat4{}, 0.5f, true);
    CHECK(system->finished(emitter));

    // A restart gives the burst again.
    system->restart(emitter);
    system->update(emitter, core::Mat4{}, 0.1f, true);
    CHECK_FALSE(system->finished(emitter));
}
