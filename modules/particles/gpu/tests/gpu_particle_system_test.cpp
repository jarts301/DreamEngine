#include "fake_device.h"

#include "dream/core/config.h"
#include "dream/core/math/matrix.h"
#include "dream/core/module_registry.h"
#include "dream/particles/particles.h"
#include "dream/rhi/rhi.h"

#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_particles_gpu(core::ModuleRegistry& registry);
} // namespace dream::modules

using namespace dream;
using namespace dream::particles;

namespace {

constexpr platform::SurfaceSize k_size{64, 64};

template <typename Interface> std::unique_ptr<Interface> make(std::string_view name) {
    core::ModuleRegistry registry;
    REQUIRE(modules::register_particles_gpu(registry).has_value());
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<Interface>(std::vector<std::string>{std::string(name)}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

// Gives any shader as a few bytes, which the fake device takes.
core::Result<std::vector<std::byte>> any_shader(std::string_view path) {
    if (path.find("particles_simulate_compute.comp") == std::string_view::npos) {
        return core::Error{core::ErrorCode::NotFound, std::string(path)};
    }
    return std::vector<std::byte>(4);
}

// What the module asks of each simulate step, as gpu_particle_system.cpp lays it out.
struct StepUniforms {
    core::Mat4 transform;
    core::Vec4 timing;
    std::array<std::uint32_t, 4> counts{};
    std::array<std::uint32_t, 4> flags{};
};

// Keeps the uniforms of each step the module records, and nothing else.
class RecordedSteps final : public rhi::CommandList {
public:
    std::vector<StepUniforms> steps;

    void set_uniforms(std::span<const std::byte> data) override {
        REQUIRE(data.size() == sizeof(StepUniforms));
        std::memcpy(&m_uniforms, data.data(), sizeof(StepUniforms));
    }
    void dispatch(rhi::PipelineHandle /*pipeline*/, std::array<std::uint32_t, 3> /*groups*/) override {
        steps.push_back(m_uniforms);
    }

    void begin_render_pass(const rhi::ClearColor& /*color*/) override {}
    void begin_render_pass(const rhi::RenderTargets& /*targets*/) override {}
    void end_render_pass() override {}
    void bind_pipeline(rhi::PipelineHandle /*pipeline*/) override {}
    void bind_vertex_buffer(rhi::BufferHandle /*buffer*/) override {}
    void bind_index_buffer(rhi::BufferHandle /*buffer*/, rhi::IndexFormat /*format*/) override {}
    void push_constants(std::span<const std::byte> /*data*/) override {}
    void set_draw_uniforms(std::span<const std::byte> /*data*/) override {}
    void update_texture(rhi::TextureHandle /*texture*/, std::uint32_t /*first_row*/,
                        std::span<const std::byte> /*rows*/) override {}
    void bind_texture(std::uint32_t /*slot*/, rhi::TextureHandle /*texture*/) override {}
    void draw_indexed(std::uint32_t /*index_count*/) override {}
    void draw_indexed_range(std::uint32_t /*first_index*/, std::uint32_t /*index_count*/) override {}
    bool draw_vertices(std::span<const std::byte> /*vertices*/,
                       std::uint32_t /*vertex_count*/) override {
        return true;
    }
    bool bind_frame_geometry(std::span<const std::byte> /*vertices*/,
                             std::span<const std::uint32_t> /*indices*/) override {
        return true;
    }
    bool bind_instances(std::span<const std::byte> /*instances*/) override {
        return true;
    }
    void bind_instance_buffer(rhi::BufferHandle /*buffer*/, std::uint64_t /*offset*/) override {}
    void draw_indexed_instanced(std::uint32_t /*first_index*/, std::uint32_t /*index_count*/,
                                std::uint32_t /*instance_count*/) override {}
    void set_scissor(std::optional<rhi::ScissorRect> /*rect*/) override {}
    void bind_storage_buffer(std::uint32_t /*slot*/, rhi::BufferHandle /*buffer*/) override {}

private:
    StepUniforms m_uniforms;
};

struct Fixture {
    std::unique_ptr<rhi::Device> device = std::make_unique<particles::tests::FakeDevice>();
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
    const auto device = std::make_unique<particles::tests::FakeDevice>();
    const auto missing = [](std::string_view path) -> core::Result<std::vector<std::byte>> {
        return core::Error{core::ErrorCode::NotFound, std::string(path)};
    };
    CHECK_FALSE(system->attach(*device, missing).has_value());
}

TEST_CASE_FIXTURE(Fixture, "The gpu particle module draws the slots its newborn took") {
    const EmitterHandle emitter =
        system->create_emitter(EmitterDesc{.rate = 100.0f, .max_particles = 500}).value();
    system->update(emitter, core::Mat4{}, 0.1f, true);
    const GpuParticles drawn = record(emitter);
    CHECK(drawn.instances.is_valid());
    // Ten born, in the first ten of its 500 slots.
    CHECK(drawn.count == 10);
    CHECK(drawn.first == 0);
    CHECK(drawn.slots == 500);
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
    // What the CPU module refuses is refused here too.
    CHECK_FALSE(system->create_emitter(EmitterDesc{.cone_angle = 4.0f}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.drag = -1.0f}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.frame_rate = -1.0f}).has_value());
    CHECK_FALSE(system->create_emitter(EmitterDesc{.size = {-1.0f, 1.0f}}).has_value());
    EmitterDesc backwards;
    backwards.size_over_life.keys = {CurveKey{0.5f, 1.0f}, CurveKey{0.2f, 2.0f}};
    backwards.size_over_life.count = 2;
    CHECK_FALSE(system->create_emitter(backwards).has_value());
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
    CHECK(trailed.count == 10);
    // None to read on the CPU.
    CHECK(system->trail_points(with).empty());
    CHECK(system->trail_lengths(with).empty());
    system->destroy_emitter(without);
    system->destroy_emitter(with);
}

TEST_CASE_FIXTURE(Fixture, "The gpu particle module draws only the slots that may hold the living") {
    const EmitterHandle emitter = system->create_emitter(EmitterDesc{.burst = 20,
                                                                     .loop = false,
                                                                     .max_particles = 64,
                                                                     .lifetime = {0.5f, 1.0f}})
                                      .value();
    system->update(emitter, core::Mat4{}, 0.1f, true);
    GpuParticles drawn = record(emitter);
    CHECK(drawn.count == 20);
    CHECK(drawn.first == 0);
    // Still within the longest lifetime.
    system->update(emitter, core::Mat4{}, 0.8f, true);
    CHECK(record(emitter).count == 20);
    // Past it, every one has died, and none is drawn.
    system->update(emitter, core::Mat4{}, 0.3f, true);
    CHECK(record(emitter).count == 0);

    // Bursts take the slots after, wrapping to the first: the newest 64 may live.
    system->burst(emitter, core::Mat4{}, 50);
    drawn = record(emitter);
    CHECK(drawn.count == 50);
    CHECK(drawn.first == 20);
    system->burst(emitter, core::Mat4{}, 30);
    drawn = record(emitter);
    CHECK(drawn.count == 64);
    CHECK(drawn.first == (20 + 80) % 64);
    CHECK(drawn.slots == 64);

    // A restart empties every slot.
    system->restart(emitter);
    CHECK(record(emitter).count == 0);
    system->destroy_emitter(emitter);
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

TEST_CASE_FIXTURE(Fixture, "The gpu particle module gives off each burst from its own place") {
    const EmitterHandle emitter =
        system->create_emitter(EmitterDesc{.max_particles = 64}).value();
    const core::Mat4 here = core::translation(core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Mat4 left = core::translation(core::Vec3{-4.0f, 0.0f, 0.0f});
    const core::Mat4 right = core::translation(core::Vec3{4.0f, 0.0f, 0.0f});
    // Two feet landing in one frame, from one emitter moved to each, then the frame's update from
    // where it is now.
    system->burst(emitter, left, 5);
    system->burst(emitter, right, 7);
    system->burst(emitter, here, 3);
    system->update(emitter, here, 1.0f / 60.0f, true);

    RecordedSteps commands;
    static_cast<void>(system->record(emitter, commands));
    REQUIRE(commands.steps.size() == 3);
    if (commands.steps.size() != 3) {
        return; // REQUIRE goes on without exceptions.
    }
    // The frame's step, with the burst from where the emitter is.
    CHECK(commands.steps[0].transform.columns[3].x == 1.0f);
    CHECK(commands.steps[0].counts[2] == 3);
    CHECK(commands.steps[0].timing.x > 0.0f);
    // Then each burst from elsewhere, only born, from its own place, in the next slots.
    CHECK(commands.steps[1].transform.columns[3].x == -4.0f);
    CHECK(commands.steps[1].counts[2] == 5);
    CHECK(commands.steps[1].counts[1] == 3);
    CHECK(commands.steps[1].timing.x == 0.0f);
    CHECK(commands.steps[2].transform.columns[3].x == 4.0f);
    CHECK(commands.steps[2].counts[2] == 7);
    CHECK(commands.steps[2].counts[1] == 8);
    // With different random values for each particle.
    CHECK(commands.steps[2].flags[2] == 8);

    // Nothing is owed after.
    RecordedSteps next;
    system->update(emitter, here, 1.0f / 60.0f, true);
    static_cast<void>(system->record(emitter, next));
    REQUIRE(next.steps.size() == 1);
    if (next.steps.size() != 1) {
        return; // REQUIRE goes on without exceptions.
    }
    CHECK(next.steps[0].counts[2] == 0);

    // Particles kept in the emitter's space are drawn where it is, so their bursts are too.
    const EmitterHandle local =
        system->create_emitter(EmitterDesc{.max_particles = 64, .local_space = true}).value();
    system->burst(local, left, 5);
    system->update(local, here, 1.0f / 60.0f, true);
    RecordedSteps held;
    static_cast<void>(system->record(local, held));
    REQUIRE(held.steps.size() == 1);
    if (held.steps.size() != 1) {
        return; // REQUIRE goes on without exceptions.
    }
    CHECK(held.steps[0].counts[2] == 5);
    system->destroy_emitter(emitter);
    system->destroy_emitter(local);
}
