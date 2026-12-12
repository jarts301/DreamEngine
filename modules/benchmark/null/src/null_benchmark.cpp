// Measures nothing (ADR 0105), for games that choose their quality without drawing anything extra.

#include "dream/benchmark/benchmark.h"
#include "dream/core/module_registry.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace benchmark;

class NullBenchmark final : public Benchmark {
public:
    core::Result<void> start(rhi::Device& /*device*/, const FileReader& /*read_file*/) override {
        return {};
    }

    void record(rhi::CommandList& /*commands*/, double /*seconds_since_last*/) override {}

    void frame_measured(double /*gpu_seconds*/) override {}

    bool finished() const override {
        return true;
    }

    std::optional<Score> score() const override {
        return std::nullopt;
    }

    std::string_view workload() const override {
        return "none";
    }
};

core::Result<std::unique_ptr<Benchmark>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Benchmark>{std::make_unique<NullBenchmark>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_benchmark_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Benchmark>{.name = "null", .create = &create});
}

} // namespace dream::modules
