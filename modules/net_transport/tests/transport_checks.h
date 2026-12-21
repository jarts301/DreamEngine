#pragma once

// What every net_transport backend must do (ADR 0114), checked by each backend's tests with its own
// transports. Everything runs on this device, on 127.0.0.1, so no firewall is asked.

#include "dream/net_transport/net_transport.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace dream::net_transport::checks {

using Make = std::function<std::unique_ptr<TransportBackend>()>;

// Polls both ends, keeping what each heard, until `done` says so or `milliseconds` pass.
struct Pair {
    std::unique_ptr<TransportBackend> host;
    std::unique_ptr<TransportBackend> guest;
    std::vector<Event> host_heard;
    std::vector<Event> guest_heard;

    bool pump(const std::function<bool()>& done, int milliseconds = 5000) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
        while (std::chrono::steady_clock::now() < deadline) {
            host->poll(host_heard);
            guest->poll(guest_heard);
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

inline std::size_t count(const std::vector<Event>& events, Event::Kind kind) {
    return static_cast<std::size_t>(std::ranges::count_if(
        events, [kind](const Event& event) { return event.kind == kind; }));
}

inline std::vector<std::byte> bytes(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    for (const int value : values) {
        out.push_back(static_cast<std::byte>(value));
    }
    return out;
}

// A host on 127.0.0.1 and a guest connected to it.
inline Pair connected(const Make& make, std::uint16_t port, PeerId& guest_peer) {
    Pair pair{.host = make(), .guest = make()};
    REQUIRE(pair.host->available());
    REQUIRE(pair.host
                ->host(HostDesc{.address = "127.0.0.1", .port = port, .max_peers = 2, .game = "check"})
                .has_value());
    REQUIRE(pair.host->port() == port);
    const core::Result<PeerId> peer =
        pair.guest->connect(ConnectDesc{.address = "127.0.0.1", .port = port});
    REQUIRE(peer.has_value());
    guest_peer = peer.value();
    REQUIRE(guest_peer != 0);
    REQUIRE(pair.pump([&] {
        return count(pair.host_heard, Event::Kind::Connected) == 1 &&
               count(pair.guest_heard, Event::Kind::Connected) == 1;
    }));
    CHECK(pair.guest_heard.front().peer == guest_peer);
    return pair;
}

inline void run(const Make& make, std::uint16_t port) {
    SUBCASE("Peers connect, and reliable messages arrive in order") {
        PeerId to_host = 0;
        Pair pair = connected(make, port, to_host);
        const PeerId to_guest = pair.host_heard.front().peer;
        pair.host_heard.clear();
        pair.guest_heard.clear();

        for (int i = 0; i < 100; ++i) {
            REQUIRE(pair.guest->send(to_host, 0, Delivery::Reliable, bytes({i, i + 1}))
                        .has_value());
        }
        REQUIRE(pair.host->send(to_guest, 1, Delivery::Unreliable, bytes({7})).has_value());
        REQUIRE(pair.pump([&] {
            return count(pair.host_heard, Event::Kind::Received) == 100 &&
                   count(pair.guest_heard, Event::Kind::Received) == 1;
        }));
        for (int i = 0; i < 100; ++i) {
            const Event& event = pair.host_heard[static_cast<std::size_t>(i)];
            CHECK(event.peer == to_guest);
            CHECK(event.channel == 0);
            CHECK(event.delivery == Delivery::Reliable);
            CHECK(event.data == bytes({i, i + 1}));
        }
        CHECK(pair.guest_heard.front().channel == 1);
        CHECK(pair.guest_heard.front().delivery == Delivery::Unreliable);
        CHECK(pair.guest_heard.front().data == bytes({7}));
        CHECK(pair.guest->stats(to_host).bytes_sent == 200);
        CHECK(pair.host->stats(to_guest).bytes_received == 200);
    }

    // Encryption opens a message by how it was sent, so one the transport splits, or sends
    // another way, must still be reported as the kind it was given as.
    SUBCASE("A message of any size arrives whole, as the kind it was sent as") {
        PeerId to_host = 0;
        Pair pair = connected(make, port, to_host);
        std::size_t sent = 0;
        for (const Delivery delivery : {Delivery::Unreliable, Delivery::Reliable}) {
            for (const std::size_t size : {1200u, 1350u, 1400u, 3000u, 9000u}) {
                CAPTURE(size);
                std::vector<std::byte> data(size);
                for (std::size_t i = 0; i < size; ++i) {
                    data[i] = static_cast<std::byte>(i * 7 + size);
                }
                REQUIRE(pair.guest->send(to_host, 1, delivery, data).has_value());
                ++sent;
                REQUIRE(pair.pump(
                    [&] { return count(pair.host_heard, Event::Kind::Received) == sent; }));
                CHECK(pair.host_heard.back().delivery == delivery);
                CHECK(pair.host_heard.back().data == data);
            }
        }
    }

    SUBCASE("Sending to a peer or a channel that isn't there fails") {
        PeerId to_host = 0;
        Pair pair = connected(make, port, to_host);
        CHECK_FALSE(pair.guest->send(to_host + 100, 0, Delivery::Reliable, bytes({1})).has_value());
        CHECK_FALSE(pair.guest->send(to_host, 2, Delivery::Reliable, bytes({1})).has_value());
        CHECK(pair.guest->stats(to_host + 100).bytes_sent == 0);
    }

    SUBCASE("A disconnected peer is told") {
        PeerId to_host = 0;
        Pair pair = connected(make, port, to_host);
        pair.guest->disconnect(to_host);
        REQUIRE(pair.pump([&] {
            return count(pair.host_heard, Event::Kind::Disconnected) == 1 &&
                   count(pair.guest_heard, Event::Kind::Disconnected) == 1;
        }));
        CHECK_FALSE(pair.guest->send(to_host, 0, Delivery::Reliable, bytes({1})).has_value());
    }

    SUBCASE("Closing a host disconnects its guests") {
        PeerId to_host = 0;
        Pair pair = connected(make, port, to_host);
        pair.host->close();
        CHECK(pair.host->port() == 0);
        REQUIRE(pair.pump(
            [&] { return count(pair.guest_heard, Event::Kind::Disconnected) == 1; }));
        CHECK(pair.guest_heard.back().peer == to_host);
    }

    SUBCASE("A search finds a host of the same game, and only that") {
        Pair pair{.host = make(), .guest = make()};
        REQUIRE(pair.host
                    ->host(HostDesc{.address = "127.0.0.1", .port = port, .game = "check"})
                    .has_value());
        REQUIRE(pair.guest->search(SearchDesc{.port = port, .game = "other"}).has_value());
        REQUIRE(pair.guest->search(SearchDesc{.port = port, .game = "check"}).has_value());
        REQUIRE(pair.pump([&] { return count(pair.guest_heard, Event::Kind::Found) >= 1; }));
        // Whatever else answers on other networks, this device's host does.
        const bool found = std::ranges::any_of(pair.guest_heard, [&](const Event& event) {
            return event.kind == Event::Kind::Found && event.address == "127.0.0.1" &&
                   event.port == port;
        });
        CHECK(found);
        // The other game's search found nothing: more would have come by now.
        pair.pump([] { return false; }, 300);
        CHECK(count(pair.guest_heard, Event::Kind::Found) == 1);
    }

    SUBCASE("Hosting twice on one port fails") {
        const std::unique_ptr<TransportBackend> first = make();
        const std::unique_ptr<TransportBackend> second = make();
        REQUIRE(first->host(HostDesc{.address = "127.0.0.1", .port = port}).has_value());
        CHECK_FALSE(second->host(HostDesc{.address = "127.0.0.1", .port = port}).has_value());
        CHECK_FALSE(first->host(HostDesc{.address = "127.0.0.1", .port = static_cast<std::uint16_t>(port + 2)}).has_value());
    }
}

} // namespace dream::net_transport::checks
