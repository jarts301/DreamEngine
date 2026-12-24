// A made-up store account (ADR 0152), to try a game's linking and signing in before it has a
// store's. Its proofs are for the `test` account, which online services take only when set up for
// tests: `local`, or `nakama` with [online_services.nakama] test_accounts. Never ship a game with
// it: anyone who knows the name is that player.
//
//     [player_account.local]
//     name = "tester"         # The account's name: 3 to 32 letters, digits, '_' and '-'.
//     signed_in = true        # False: asking silently is Cancelled until the player is asked.
//     cancel = false          # The player always closes the store's dialog.
//     fail = false            # Every request fails.

#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/player_account/player_account.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace player_account;

struct Settings {
    std::string name = "tester";
    bool signed_in = true;
    bool cancel = false;
    bool fail = false;
};

class LocalPlayerAccount final : public PlayerAccountService {
public:
    explicit LocalPlayerAccount(Settings settings) : m_settings(std::move(settings)) {}

    bool available() const override {
        return true;
    }

    std::string_view account() const override {
        return k_test;
    }

    core::Result<void> start() override {
        return {};
    }

    void request_proof(Ask ask) override {
        if (m_settings.fail) {
            m_pending.push_back(
                Event{.kind = EventKind::Failed,
                      .message = "The account fails, as [player_account.local] fail asks"});
            return;
        }
        if (ask == Ask::Player) {
            m_settings.signed_in = !m_settings.cancel;
        }
        if (!m_settings.signed_in) {
            m_pending.push_back(Event{.kind = EventKind::Cancelled});
            return;
        }
        m_pending.push_back(
            Event{.kind = EventKind::Proved,
                  .proof = Proof{.account = std::string(k_test), .token = m_settings.name},
                  .name = m_settings.name});
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_pending) {
            events.push_back(std::move(event));
        }
        m_pending.clear();
    }

private:
    Settings m_settings;
    std::vector<Event> m_pending;
};

core::Result<std::unique_ptr<PlayerAccountService>> create(const core::Config& config) {
    Settings settings;
    settings.name =
        std::string(config.get_string("player_account.local.name").value_or(settings.name));
    if (settings.name.size() < 3 || settings.name.size() > 32 ||
        !std::ranges::all_of(settings.name, [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
        })) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'player_account.local.name' must be 3 to 32 letters, digits, "
                           "'_' and '-'"};
    }
    for (const auto& [name, value] : {std::pair{"signed_in", &settings.signed_in},
                                      std::pair{"cancel", &settings.cancel},
                                      std::pair{"fail", &settings.fail}}) {
        const std::string key = std::format("player_account.local.{}", name);
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<bool> set = config.get_bool(key);
        if (!set.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be true or false", key)};
        }
        *value = *set;
    }
    return std::unique_ptr<PlayerAccountService>{
        std::make_unique<LocalPlayerAccount>(std::move(settings))};
}

} // namespace

[[nodiscard]] core::Result<void> register_player_account_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<PlayerAccountService>{.name = "local", .create = &create});
}

} // namespace dream::modules
