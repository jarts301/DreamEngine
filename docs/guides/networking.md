# Networking: players on one network

This guide explains how a game connects players, sends them messages and finds a match on the same
network, and how to test it under a bad network. The design is in
[ADR 0114](../adr/0114-net-transport.md); `samples/arcade_duo` is a whole game built this way.

## In short

- List a `net_transport` module: `enet` sends over the network, `loopback` within one program for
  tests, and `null` has no network, so the game can tell and play alone.
- The runtime's `Network` is the game's end of it. One player **hosts**, the others **connect**,
  by address or after a **search** of the local network.
- Messages are bytes, sent **reliably** (they arrive, once, in order on their channel) or
  **unreliably** (they may be lost, never repeated). Send what must not be missed reliably, and
  what is replaced a moment later, such as where things are, unreliably.
- Call `update()` once a frame, then read `events()`: players connecting and leaving, messages, and
  hosts found.
- `[network.simulate]` adds latency, jitter and loss to any transport, to try the game on a worse
  network than the one at hand.
- Nothing is encrypted yet, so keep play to local networks until online play's later steps.

## Setting up

```toml
[modules.windows]
net_transport = ["enet", "null"]
# ...the rest of the project's modules.

[modules.android]
net_transport = ["enet", "null"]
```

A game made by `dream new`, or brought up to date by `dream update`, has `"enet"` in its
`vcpkg.json` already, from the SDK's. On Android the module asks for the `INTERNET` permission
itself.

```cpp
#include "dream/runtime/network.h"

runtime::Network m_network;

// In on_start:
if (core::Result<void> ready = m_network.initialize(app); !ready.has_value()) {
    return ready;
}
if (!m_network.available()) {
    // No network in this build: play alone.
}
```

## Hosting, searching and joining

```cpp
// The host. port 0 takes any free port; game names the game for searches.
m_network.host({.port = 27015, .max_peers = 3, .game = "my_game"});

// A player looking for a match: ask about once a second until a host answers.
m_network.search({.port = 27015, .game = "my_game"});

// Joining, by the address a search found, or one the player typed.
core::Result<net_transport::PeerId> host = m_network.connect({.address = "192.168.1.10", .port = 27015});
```

A search is answered by every host of the same game on the local network, each as one `Found`
event with its address and port. Hosts answer searches on the port after their own, so a game that
hosts on 27015 uses 27016 too.

On Windows, hosting on every network makes Windows ask the player, once, whether to allow the
game through its firewall. Hosting on `127.0.0.1` keeps a game to the device and asks nothing,
which suits tests.

## Each frame

```cpp
m_network.update();
for (const net_transport::Event& event : m_network.events()) {
    switch (event.kind) {
    case net_transport::Event::Kind::Connected:    // event.peer joined, or this end got in.
    case net_transport::Event::Kind::Disconnected: // event.peer left, or never answered.
    case net_transport::Event::Kind::Received:     // event.data from event.peer, on event.channel.
    case net_transport::Event::Kind::Found:        // A host at event.address and event.port.
        break;
    }
}
```

`peers()` lists who is connected. A peer that stops answering, because its game was closed or its
phone left the network, is disconnected after a few seconds, up to about thirty.

## Sending

```cpp
constexpr std::uint8_t k_events = 0;   // Throws, scores: in order, never lost.
constexpr std::uint8_t k_latest = 1;   // Where things are: only the newest matters.

m_network.send(peer, k_events, net_transport::Delivery::Reliable, bytes);
m_network.send_to_all(k_latest, net_transport::Delivery::Unreliable, bytes);
```

Two channels are open unless `HostDesc` and `ConnectDesc` ask for more. Messages on one channel
never hold up another's. Keep unreliable messages under about 1,200 bytes, so no network splits
them, and number them, so the receiver can drop one older than the last it used.

How the bytes are laid out is the game's: `arcade_duo` writes numbers one after another, with a
message type first.

## Who decides

In `arcade_duo` the host runs the physics and decides what happened, and the other player sends
only what they did, a throw. The host sends where everything is twenty times a second, and the
guest shows the latest. That keeps both in agreement, at the price of the guest seeing everything
a round trip late. Smoothing between those pictures, and showing a player's own actions before the
host answers, is what `net_replication` will do, in the next step of online play.

## Testing under a bad network

```toml
[network.simulate]
latency_ms = 150   # Added to each round trip, half each way.
jitter_ms = 20     # Up to this much more or less each way.
loss = 0.05        # Of unreliable messages, lost each way. Reliable ones arrive later instead.
```

Only one end needs it: its round trips grow by the latency both ways. Reliable messages still
arrive in order, as over a real network that resends them. `stats(peer)` reports the round trip
and loss with the simulation included.

For automatic tests, a game can play both ends in one program, a host and a guest `Network` each,
over `loopback` or over `enet` on `127.0.0.1`, as `arcade_duo`'s checks do with
`[duo] role = "both"`.
