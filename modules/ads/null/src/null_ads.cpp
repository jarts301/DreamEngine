// No ads (ADR 0096): nothing loads, for platforms and builds without them, such as a paid
// version.

#include "dream/ads/ads.h"
#include "dream/core/module_registry.h"

#include <memory>
#include <string>
#include <vector>

namespace dream::modules {
namespace {

using namespace ads;

class NullAds final : public AdService {
public:
    bool available() const override {
        return false;
    }

    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    void set_personalized(bool /*personalized*/) override {}

    void load(std::string_view placement) override {
        fail(placement);
    }

    void show(std::string_view placement) override {
        fail(placement);
    }

    void hide(std::string_view /*placement*/) override {}

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    void fail(std::string_view placement) {
        m_events.push_back(Event{.kind = EventKind::Failed,
                                 .placement = std::string(placement),
                                 .message = "There are no ads"});
    }

    std::vector<Event> m_events;
};

core::Result<std::unique_ptr<AdService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<AdService>{std::make_unique<NullAds>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_ads_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<AdService>{.name = "null", .create = &create});
}

} // namespace dream::modules
