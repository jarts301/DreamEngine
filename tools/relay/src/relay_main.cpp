// The relay (ADR 0123): rooms for players who can't reach each other, passing their messages on.
// Players' messages are encrypted from player to player above it, so it never reads them; it only
// checks each player's ticket from the game's online services, and bounds what each sends with
// [network.limits]. See tools/relay/dream.toml for its settings, and docs/guides/networking.md.
#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"
#include "dream/runtime/network.h"
#include "dream/runtime/relay.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>

using namespace dream;

namespace {

class Relay final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        const core::Config& config = app.config();
        core::Result<runtime::RelayServerSettings> settings =
            runtime::RelayServerSettings::read(config);
        if (!settings.has_value()) {
            return settings.error();
        }
        const std::int64_t port = config.get_int("relay.port").value_or(27100);
        const std::int64_t players = config.get_int("relay.max_players").value_or(1000);
        if (port < 1 || port > 65535) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'relay.port' must be from 1 to 65535"};
        }
        // ENet's own limit.
        if (players < 2 || players > 4095) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'relay.max_players' must be from 2 to 4095"};
        }
        if (core::Result<void> started = m_network.initialize(app); !started.has_value()) {
            return started;
        }
        if (!m_network.available()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The relay needs a net_transport module, such as enet"};
        }
        if (m_network.encrypted()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "The relay must not list a net_crypto module: players encrypt "
                               "from player to player, through it"};
        }
        if (core::Result<void> hosted =
                m_network.host({.port = static_cast<std::uint16_t>(port),
                                .max_peers = static_cast<std::uint32_t>(players),
                                .channels = runtime::relay::k_most_channels + 1,
                                .game = "relay"});
            !hosted.has_value()) {
            return hosted;
        }
        m_server.emplace(m_network, std::move(settings).value());
        m_report_seconds = config.get_float("relay.report_seconds").value_or(60.0);
        DREAM_LOG_INFO("The relay is ready, on UDP port {}, for {} players", m_network.port(),
                       players);
        return {};
    }

    void on_update(runtime::App& /*app*/, const core::FrameTime& time) override {
        m_network.update();
        m_server->update();
        m_since_report += time.delta_seconds;
        if (m_report_seconds > 0.0 && m_since_report >= m_report_seconds) {
            m_since_report = 0.0;
            const runtime::RelayServer::Stats stats = m_server->stats();
            const runtime::ConnectionGate* const gate = m_network.gate();
            DREAM_LOG_INFO(
                "relay: rooms={} players={} opened={} messages={} bytes={} refused={} "
                "limited={} connecting={} turned_away={} timed_out={}",
                stats.rooms, stats.players, stats.rooms_opened, stats.messages, stats.bytes,
                stats.refused, m_network.refused(), gate != nullptr ? gate->handshaking() : 0,
                gate != nullptr ? gate->turned_away() : 0, gate != nullptr ? gate->timed_out() : 0);
        }
    }

    void on_stop(runtime::App& /*app*/) override {
        m_server.reset();
        m_network.close();
    }

private:
    runtime::Network m_network;
    std::optional<runtime::RelayServer> m_server;
    double m_report_seconds = 60.0;
    double m_since_report = 0.0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<Relay>();
}
