// Nobody says anything: every conversation is over as it begins.

#include "dream/core/module_registry.h"
#include "dream/dialogue/dialogue.h"

#include <memory>

namespace dream::modules {
namespace {

using namespace dialogue;

class NullDialogue final : public Dialogue {
public:
    [[nodiscard]] std::string_view file_extension() const override {
        return {};
    }
    [[nodiscard]] core::Result<StoryHandle>
    create_story(std::span<const std::byte> /*file*/) override {
        return StoryHandle{.index = 0, .generation = 1};
    }
    void destroy_story(StoryHandle /*story*/) override {}
    void set_function(StoryHandle /*story*/, std::string_view /*name*/,
                      Function /*function*/) override {}
    [[nodiscard]] core::Result<void> start(StoryHandle /*story*/,
                                           std::string_view /*place*/) override {
        return {};
    }
    [[nodiscard]] core::Result<std::optional<Line>> next(StoryHandle /*story*/) override {
        return std::optional<Line>{};
    }
    [[nodiscard]] bool goes_on(StoryHandle /*story*/) const override {
        return false;
    }
    [[nodiscard]] std::span<const Line> choices(StoryHandle /*story*/) const override {
        return {};
    }
    [[nodiscard]] core::Result<void> choose(StoryHandle /*story*/, std::size_t /*index*/) override {
        return core::Error{core::ErrorCode::InvalidArgument, "there is nothing to choose"};
    }
    [[nodiscard]] std::optional<Value> variable(StoryHandle /*story*/,
                                                std::string_view /*name*/) const override {
        return std::nullopt;
    }
    [[nodiscard]] core::Result<void> set_variable(StoryHandle /*story*/, std::string_view /*name*/,
                                                  const Value& /*value*/) override {
        return {};
    }
    [[nodiscard]] core::Result<std::vector<std::byte>> save(StoryHandle /*story*/) const override {
        return std::vector<std::byte>{};
    }
    [[nodiscard]] core::Result<void> load(StoryHandle /*story*/,
                                          std::span<const std::byte> /*saved*/) override {
        return {};
    }
};

core::Result<std::unique_ptr<Dialogue>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Dialogue>{std::make_unique<NullDialogue>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_dialogue_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Dialogue>{.name = "null", .create = &create});
}

} // namespace dream::modules
