// No store account (ADR 0152): asking for a proof fails, for platforms without one.

#include "dream/core/module_registry.h"
#include "dream/player_account/player_account.h"

#include <memory>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace player_account;

class NullPlayerAccount final : public PlayerAccountService {
public:
    bool available() const override {
        return false;
    }

    std::string_view account() const override {
        return {};
    }

    core::Result<void> start() override {
        return {};
    }

    void request_proof(Ask /*ask*/) override {
        m_pending.push_back(
            Event{.kind = EventKind::Failed, .message = "This game has no store accounts"});
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_pending) {
            events.push_back(std::move(event));
        }
        m_pending.clear();
    }

private:
    std::vector<Event> m_pending;
};

core::Result<std::unique_ptr<PlayerAccountService>> create(const core::Config& /*config*/) {
    return std::unique_ptr<PlayerAccountService>{std::make_unique<NullPlayerAccount>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_player_account_null(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<PlayerAccountService>{.name = "null", .create = &create});
}

} // namespace dream::modules
