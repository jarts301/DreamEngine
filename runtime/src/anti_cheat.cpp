#include "dream/runtime/anti_cheat.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/network.h"
#include "dream/runtime/online_services.h"
#include "dream/runtime/replication.h"
#include "dream/runtime/rollback.h"

#include <chrono>
#include <utility>

namespace dream::runtime {

using anti_cheat::AntiCheatBackend;
using anti_cheat::Verdict;
using net_transport::Event;

AntiCheat::AntiCheat() = default;

AntiCheat::~AntiCheat() {
    shutdown();
}

core::Result<void> AntiCheat::initialize(App& app, Network& network) {
    std::unique_ptr<AntiCheatBackend> backend;
    if (app.has_module<AntiCheatBackend>()) {
        core::Result<std::unique_ptr<AntiCheatBackend>> created =
            app.create_module<AntiCheatBackend>();
        if (!created.has_value()) {
            return created.error();
        }
        backend = std::move(created).value();
    }
    initialize(std::move(backend), network);
    if (!available()) {
        DREAM_LOG_INFO("No anti_cheat module decides on what players do wrong: it is only logged");
    }
    return {};
}

void AntiCheat::initialize(std::unique_ptr<AntiCheatBackend> backend, Network& network) {
    shutdown();
    m_backend = std::move(backend);
    m_network = &network;
    m_network->on_report = [this](const anti_cheat::Report& report) { this->report(report); };
}

void AntiCheat::shutdown() {
    if (m_network != nullptr) {
        m_network->on_report = nullptr;
    }
    if (m_replication != nullptr) {
        m_replication->on_report = nullptr;
    }
    if (m_rollback != nullptr) {
        m_rollback->on_report = nullptr;
    }
    m_network = nullptr;
    m_replication = nullptr;
    m_rollback = nullptr;
}

bool AntiCheat::available() const {
    return m_backend != nullptr && m_backend->available();
}

void AntiCheat::watch(Replication& replication) {
    m_replication = &replication;
    replication.on_report = [this](const anti_cheat::Report& report) { this->report(report); };
}

void AntiCheat::watch(Rollback& rollback) {
    m_rollback = &rollback;
    rollback.on_report = [this](const anti_cheat::Report& report) { this->report(report); };
}

void AntiCheat::report(net_transport::PeerId peer, anti_cheat::Kind kind, std::string_view detail) {
    DREAM_LOG_WARNING("Peer {}: {}", peer, detail);
    report(anti_cheat::Report{.player = peer, .kind = kind, .detail = std::string(detail)});
}

void AntiCheat::report(const anti_cheat::Report& report) {
    ++m_reports;
    if (m_backend != nullptr) {
        m_backend->report(report, now());
    }
}

void AntiCheat::use_bans(OnlineServices& online) {
    m_online = &online;
}

void AntiCheat::set_account(net_transport::PeerId peer, std::string_view player_id) {
    m_accounts[peer] = std::string(player_id);
}

void AntiCheat::update() {
    if (m_network == nullptr || m_backend == nullptr) {
        return;
    }
    for (const Event& event : m_network->events()) {
        if (event.kind == Event::Kind::Disconnected) {
            m_backend->forget(event.peer);
            m_accounts.erase(event.peer);
        }
    }
    m_verdicts.clear();
    m_backend->poll(now(), m_verdicts);
    for (const Verdict& verdict : m_verdicts) {
        if (verdict.action == Verdict::Action::Warn) {
            DREAM_LOG_WARNING("Peer {} warned: {}", verdict.player, verdict.reason);
            if (on_warn) {
                on_warn(verdict.player, verdict.reason);
            }
            continue;
        }
        DREAM_LOG_WARNING("Peer {} kicked: {}", verdict.player, verdict.reason);
        if (on_kick) {
            on_kick(verdict.player, verdict.reason);
        }
        if (const auto account = m_accounts.find(verdict.player);
            verdict.ban_minutes > 0.0 && m_online != nullptr && account != m_accounts.end()) {
            DREAM_LOG_WARNING("Banning {} for {} minutes", account->second, verdict.ban_minutes);
            m_online->ban(account->second, verdict.reason, verdict.ban_minutes);
            ++m_bans;
        }
        m_network->disconnect(verdict.player);
    }
}

AntiCheat::Stats AntiCheat::stats() const {
    Stats stats;
    stats.reports = m_reports;
    stats.bans = m_bans;
    if (m_backend != nullptr) {
        stats.backend = m_backend->stats();
    }
    return stats;
}

double AntiCheat::now() const {
    if (m_clock) {
        return m_clock();
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace dream::runtime
