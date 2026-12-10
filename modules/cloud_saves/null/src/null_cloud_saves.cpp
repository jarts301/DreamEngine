// No cloud saves (ADR 0095): there are no slots, and saving fails, for platforms whose store has no
// cloud. A game keeps its saves in its user folder there, as it does anyway.

#include "dream/cloud_saves/cloud_saves.h"
#include "dream/core/module_registry.h"

#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
namespace {

using namespace cloud_saves;

class NullCloudSaves final : public CloudSaveService {
public:
    bool available() const override {
        return false;
    }

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    void request_list() override {
        m_events.push_back(Event{.kind = EventKind::Listed});
    }

    void load(std::string_view slot) override {
        m_events.push_back(Event{.kind = EventKind::Missing, .slot = std::string(slot)});
    }

    void save(std::string_view slot, std::string_view /*data*/,
              std::string_view /*description*/) override {
        fail(slot);
    }

    void resolve(std::string_view slot, Keep /*keep*/) override {
        fail(slot);
    }

    void remove(std::string_view slot) override {
        m_events.push_back(Event{.kind = EventKind::Removed, .slot = std::string(slot)});
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    void fail(std::string_view slot) {
        m_events.push_back(Event{.kind = EventKind::Failed,
                                 .slot = std::string(slot),
                                 .message = "There is no cloud to save to"});
    }

    std::vector<Event> m_events;
};

core::Result<std::unique_ptr<CloudSaveService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<CloudSaveService>{std::make_unique<NullCloudSaves>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_cloud_saves_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<CloudSaveService>{.name = "null", .create = &create});
}

} // namespace dream::modules
