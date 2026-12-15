# 0114. Moving packets: the net_transport interface

- Status: Accepted
- Date: 2026-12-14

## Context

Phase 16 brings online play, in four interfaces planned on the roadmap: `net_transport`, which
moves packets; `net_replication`, which keeps worlds in sync; `online_services`, for accounts and
matchmaking; and later `voice_chat`. This is the first. Nothing in the engine opened a socket
before, apart from HTTP requests, which the platform sends (ADR 0043).

A game needs to connect players, send them messages, some of which must arrive and some of which
are better lost than late, and find a match on the same network without typing an address. It also
has to be tested under a bad network, long before one is at hand.

## Decision

### The interface

`interfaces/net_transport`, namespace `dream::net_transport`. One `TransportBackend` is a player's
end of the network:

- **`host`** opens a port that others connect to, for at most `max_peers` players, and answers searches for
  the game on the next port up. An address of `127.0.0.1` keeps it to this device.
- **`connect`** starts connecting to a host by address or name and port, and gives the new peer's
  id at once. `Connected` follows, or `Disconnected` if no host answers.
- **`search`** asks the local network once which hosts run the same game, and each answer comes as
  a `Found` event with the host's address and port. A game asks again every second or so while it
  waits.
- **`send`** sends bytes to a peer on a channel, **reliable** (they arrive, once, in order on their
  channel) or **unreliable** (they may be lost or arrive out of order, never twice). Unreliable
  messages should stay under about 1,200 bytes, so a network never splits them.
- **`poll`** gives what happened since the last call: `Connected`, `Disconnected`, `Received` and
  `Found`. It never waits, and is called once a frame.
- **`stats`** gives a peer's round trip, its packet loss, and the bytes sent and received.

Peers are numbered by each end on its own. A transport can host and connect at once, so a player
who hosts plays in the same program.

### Backends

| Module | What it is |
|---|---|
| `enet` | [ENet](https://github.com/lsalzman/enet) 1.3 (MIT): UDP with reliable and unreliable channels. Searches are UDP broadcasts on the port after the host's, answered by the host to the asker alone. It asks Android for `INTERNET` |
| `loopback` | Every transport in the same program, connected through memory, by port; nothing is lost or late. For tests, and for a game's own checks |
| `null` | No network: hosting, connecting and searching fail, so a game can tell and play alone |

Valve's GameNetworkingSockets, WebSockets and Steam's networking come later, as the roadmap says.

### The runtime's Network

`runtime::Network` creates the project's backend, when it lists one, and keeps each frame's events:

```toml
[modules.windows]
net_transport = ["enet", "null"]

[network.simulate]       # Optional, for testing: a worse network than the real one.
latency_ms = 150         # Added to each round trip, half each way.
jitter_ms = 20           # Up to this much more or less each way.
loss = 0.05              # Of unreliable messages, lost each way; reliable ones arrive later.
```

```cpp
m_network.initialize(app);
m_network.host({.port = 27015, .game = "arcade"});
...
m_network.update();                    // Once a frame.
for (const net_transport::Event& event : m_network.events()) { ... }
```

**The simulation wraps any backend**, so every networked feature is tested under the same bad
network, from the first step, on any transport. It delays what is sent and what arrives by half the
latency each, give or take the jitter, keeps reliable messages in order, and turns a lost reliable
message into a late one, as a resend would. Only the side that simulates needs to: its round trips
grow by the latency, both ways.

### The sample

`arcade_duo` is the arcade sample for two players on one network: one hosts and runs the physics,
the other joins, from a search or an address in `dream.toml`. Both throw at the same towers, and
each scores the crates their balls knock first. The host sends what the world looks like twenty
times a second, unreliably; throws, scores and restarts are reliable. The guest shows the latest
picture it got: keeping it smooth, and predicting a guest's own throws, is `net_replication`'s job,
the next step.

## Consequences

- A game takes networking only by listing a `net_transport` module; others link nothing new.
  ENet is in the SDK's `vcpkg.json`, so `dream new` and `dream update` (ADR 0113) give it to every
  game's, and vcpkg builds it, small as it is, for games that don't use it too.
- Hosting on Windows opens a port on every network unless the address is `127.0.0.1`, which makes
  Windows ask the player whether to allow it, once. Phones don't ask.
- Nothing is encrypted yet. Until encryption comes, before anything is sent over the internet
  (step 4), play stays on local networks.
- ENet runs on the game's thread, in `poll`: a long frame delays its answers, and a peer that hears
  nothing for about 30 seconds is disconnected.
