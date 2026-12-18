#include "dream/core/config.h"
#include "dream/runtime/anti_cheat.h"
#include "dream/runtime/network.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::net_transport;
using anti_cheat::Kind;
using anti_cheat::Report;
using anti_cheat::Verdict;

namespace {

// Events for the host to read, and the peers it disconnected.
struct Line {
    std::deque<Event> inbox;
    std::vector<PeerId> disconnected;
    std::vector<std::pair<PeerId, std::string>> sent;
};

class LineTransport final : public TransportBackend {
public:
    explicit LineTransport(Line& line) : m_line(line) {}

    bool available() const override {
        return true;
    }
    core::Result<void> host(const HostDesc& /*desc*/) override {
        return {};
    }
    core::Result<PeerId> connect(const ConnectDesc& /*desc*/) override {
        return PeerId{1};
    }
    core::Result<void> search(const SearchDesc& /*desc*/) override {
        return {};
    }
    core::Result<void> send(PeerId peer, std::uint8_t /*channel*/, Delivery /*delivery*/,
                            std::span<const std::byte> data) override {
        m_line.sent.emplace_back(peer, std::string(reinterpret_cast<const char*>(data.data()),
                                                   data.size()));
        return {};
    }
    void disconnect(PeerId peer) override {
        m_line.disconnected.push_back(peer);
    }
    void poll(std::vector<Event>& events) override {
        for (Event& event : m_line.inbox) {
            events.push_back(std::move(event));
        }
        m_line.inbox.clear();
    }
    PeerStats stats(PeerId /*peer*/) const override {
        return {};
    }
    std::uint16_t port() const override {
        return 0;
    }
    void close() override {}

private:
    Line& m_line;
};

Event message(PeerId peer, std::size_t size = 10) {
    return Event{.kind = Event::Kind::Received,
                 .peer = peer,
                 .channel = 0,
                 .data = std::vector<std::byte>(size, std::byte{1})};
}

std::size_t received(const runtime::Network& network) {
    std::size_t count = 0;
    for (const Event& event : network.events()) {
        count += event.kind == Event::Kind::Received ? 1 : 0;
    }
    return count;
}

struct Host {
    Line line;
    runtime::Network network;
    double time = 0.0;
    std::vector<Report> reports;

    explicit Host(const std::string& toml = "", bool hosting = true) {
        // These check what is above the network: its connections are the transport's own.
        const core::Config config =
            core::Config::parse(std::string(toml) + "\n[network.reconnect]\nenabled = false\n").value();
        REQUIRE(network.initialize(config, std::make_unique<LineTransport>(line)).has_value());
        network.set_clock([this] { return time; });
        network.on_report = [this](const Report& report) { reports.push_back(report); };
        if (hosting) {
            REQUIRE(network.host({}).has_value());
        }
        line.inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = 4});
        line.inbox.push_back(Event{.kind = Event::Kind::Connected, .peer = 5});
        network.update();
    }

    // `count` messages from `peer`, then an update.
    std::size_t send(PeerId peer, std::size_t count, std::size_t size = 10) {
        for (std::size_t i = 0; i < count; ++i) {
            line.inbox.push_back(message(peer, size));
        }
        network.update();
        return received(network);
    }
};

// Decides as a test says: kicks on any report of kind `kicks`, warns on any other.
class ScriptedBackend final : public anti_cheat::AntiCheatBackend {
public:
    explicit ScriptedBackend(std::vector<Report>& reports) : m_reports(reports) {}

    bool available() const override {
        return true;
    }
    void report(const Report& report, double /*now_seconds*/) override {
        m_reports.push_back(report);
        m_pending.push_back(Verdict{.player = report.player,
                                    .action = report.kind == Kind::InvalidInput
                                                  ? Verdict::Action::Kick
                                                  : Verdict::Action::Warn,
                                    .reason = "Disconnected: invalid actions"});
    }
    void poll(double /*now_seconds*/, std::vector<Verdict>& verdicts) override {
        for (Verdict& verdict : m_pending) {
            verdicts.push_back(std::move(verdict));
        }
        m_pending.clear();
    }
    void forget(anti_cheat::PlayerId player) override {
        forgotten.push_back(player);
    }
    std::optional<double> score(anti_cheat::PlayerId /*player*/) const override {
        return std::nullopt;
    }
    anti_cheat::Stats stats() const override {
        return {};
    }

    std::vector<anti_cheat::PlayerId> forgotten;

private:
    std::vector<Report>& m_reports;
    std::vector<Verdict> m_pending;
};

} // namespace

TEST_CASE("A host drops a player's messages beyond a second's worth, and reports it once") {
    Host host("[network.limits]\nmessages_per_second = 100\n");
    CHECK(host.send(4, 100) == 100);
    // A flood: nothing more until time passes.
    CHECK(host.send(4, 400) == 0);
    CHECK(host.network.refused() == 400);
    REQUIRE(host.reports.size() == 1);
    CHECK(host.reports[0].player == 4);
    CHECK(host.reports[0].kind == Kind::TooManyMessages);
    // The other player is untouched.
    CHECK(host.send(5, 50) == 50);
    // Half a second later, half a second's worth; the next report waits for a second to pass.
    host.time = 0.5;
    CHECK(host.send(4, 80) == 50);
    CHECK(host.reports.size() == 1);
    host.time = 1.5;
    CHECK(host.send(4, 120) == 100);
    // Everything refused since the first report: the flood's other 399, then 30, then this one.
    REQUIRE(host.reports.size() == 2);
    CHECK(host.reports[1].count == 430);
}

TEST_CASE("A host refuses messages too large, and bytes beyond the limit") {
    Host host("[network.limits]\nlargest_message = 1000\nbytes_per_second = 5000\n");
    CHECK(host.send(4, 1, 1001) == 0);
    REQUIRE(host.reports.size() == 1);
    CHECK(host.reports[0].kind == Kind::MessageTooLarge);
    CHECK(host.send(4, 6, 1000) == 5);
    REQUIRE(host.reports.size() == 2);
    CHECK(host.reports[1].kind == Kind::TooManyBytes);
}

TEST_CASE("A player takes everything from the host they joined, and 0 means no limit") {
    Host guest("[network.limits]\nmessages_per_second = 10\n", false);
    CHECK(guest.send(4, 500) == 500);
    Host unlimited("[network.limits]\nmessages_per_second = 0\nbytes_per_second = 0\n"
                   "largest_message = 0\n");
    CHECK(unlimited.send(4, 2000) == 2000);
    CHECK(unlimited.send(4, 1, 1'000'000) == 1);
    CHECK(unlimited.reports.empty());
}

TEST_CASE("The network reads its limits, and refuses wrong ones") {
    const auto read = [](const std::string& toml) {
        return runtime::Network::read_limits(core::Config::parse(toml).value());
    };
    const auto defaults = read("");
    REQUIRE(defaults.has_value());
    CHECK(defaults.value().messages_per_second == 300.0);
    CHECK(defaults.value().largest_message == 64 * 1024);
    CHECK(read("[network.limits]\nbytes_per_second = 1000\n").value().bytes_per_second == 1000.0);
    CHECK_FALSE(read("[network.limits]\nmessages_per_second = -1\n").has_value());
    CHECK_FALSE(read("[network.limits]\nlargest_message = \"big\"\n").has_value());
}

TEST_CASE("AntiCheat passes the network's reports on, and kicks as its backend decides") {
    Host host("[network.limits]\nmessages_per_second = 10\n");
    std::vector<Report> reports;
    auto backend = std::make_unique<ScriptedBackend>(reports);
    ScriptedBackend* scripted = backend.get();
    runtime::AntiCheat anti_cheat;
    anti_cheat.initialize(std::move(backend), host.network);
    CHECK(anti_cheat.available());
    std::vector<std::pair<PeerId, std::string>> warned;
    std::vector<std::pair<PeerId, std::string>> kicked;
    anti_cheat.on_warn = [&](PeerId peer, std::string_view reason) {
        warned.emplace_back(peer, reason);
    };
    anti_cheat.on_kick = [&](PeerId peer, std::string_view reason) {
        kicked.emplace_back(peer, reason);
    };

    host.send(4, 50);
    anti_cheat.update();
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].kind == Kind::TooManyMessages);
    CHECK(warned.size() == 1);
    CHECK(host.line.disconnected.empty());

    anti_cheat.report(5, Kind::InvalidInput, "a throw from afar");
    anti_cheat.update();
    REQUIRE(kicked.size() == 1);
    CHECK(kicked[0].first == 5);
    CHECK(kicked[0].second == "Disconnected: invalid actions");
    CHECK(host.line.disconnected == std::vector<PeerId>{5});
    CHECK(anti_cheat.stats().reports == 2);

    host.line.inbox.push_back(Event{.kind = Event::Kind::Disconnected, .peer = 5});
    host.network.update();
    anti_cheat.update();
    CHECK(scripted->forgotten == std::vector<anti_cheat::PlayerId>{5});

    // Shut down, it hears nothing more.
    anti_cheat.shutdown();
    host.send(4, 50);
    CHECK(reports.size() == 2);
}

TEST_CASE("Without a backend AntiCheat only counts reports, and kicks nobody") {
    Host host;
    runtime::AntiCheat anti_cheat;
    anti_cheat.initialize(nullptr, host.network);
    CHECK_FALSE(anti_cheat.available());
    anti_cheat.report(4, Kind::InvalidInput, "a throw from afar");
    anti_cheat.update();
    CHECK(host.line.disconnected.empty());
    CHECK(anti_cheat.stats().reports == 1);
}
