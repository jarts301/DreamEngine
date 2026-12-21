# Networking: players on one network

This guide explains how a game connects players, sends them messages and finds a match on the same
network, how to keep their worlds in step, and how to test it under a bad network. The design is
in ADRs [0114](../adr/0114-net-transport.md), [0115](../adr/0115-net-replication.md),
[0118](../adr/0118-encrypted-transport.md) and [0123](../adr/0123-relay.md);
`samples/arcade_duo` is a whole game built this way. Players on different networks reach each
other through a dedicated server or a [relay](#through-a-relay).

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
- The runtime's `Replication`, with a `net_replication` module, keeps the guests' worlds in step
  with the host's: entities with a `Replicated` component are sent, others' are shown smoothly a
  little behind, and what a player controls moves at once. Each player can be sent only what they
  may see: see [Sending each player only what they may see](#sending-each-player-only-what-they-may-see).
- Fighting games and other fast games between a few players can use **rollback** instead, where
  every player runs the whole game and only inputs are sent: see [Rollback](rollback.md).
- `[network.simulate]` adds latency, jitter and loss to any transport, to try the game on a worse
  network than the one at hand.
- A game's host can also be a **dedicated server** without a player, built with `SERVER` and run
  in a container: see [Dedicated servers](dedicated-servers.md).
- A `net_crypto` module, `sodium`, encrypts every message, and lets a player check a server is the
  one they meant: see [Encryption](#encryption).
- A player who drops, as a phone does when it shows another app, comes back to the same match by
  itself within 15 seconds; meanwhile the game hears Waiting, and Back: see
  [When a player drops](#when-a-player-drops).
- Players play only with the **same version** of the game: searches find only its hosts, and a
  host or a relay room turns away another, saying which side should update: see
  [Game versions](#game-versions).

## Setting up

```toml
[modules.windows]
net_transport = ["enet", "null"]
net_crypto = ["sodium", "null"]
net_replication = ["snapshot", "null"]
# ...the rest of the project's modules.

[modules.android]
net_transport = ["enet", "null"]
net_crypto = ["sodium", "null"]
net_replication = ["snapshot", "null"]
```

A game made by `dream new`, or brought up to date by `dream update`, has `"enet6"` in its
`vcpkg.json` already, from the SDK's: the `enet` module is built on enet6, ENet with IPv6. On
Android the module asks for the `INTERNET` permission itself.

`enet` works over IPv4 and IPv6 (ADR [0125](../adr/0125-ipv6.md)). A host on every network, the
default, takes both. `connect` takes an address of either kind, or a name, and goes over IPv4
where the network has it and over IPv6 where it hasn't, as on the IPv6-only network Apple reviews
iPhone games on. Give servers and the relay by name, so that such a network can translate them.
Searches find hosts over IPv4 only.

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

On Apple devices (ADR [0126](../adr/0126-local-network-on-apple-devices.md)):

- `enet` declares why the game uses the local network (`NSLocalNetworkUsageDescription`), in its
  `ios/info.plist` and `macos/info.plist`, for the question iOS and macOS may ask the player.
- **An iPhone can't search.** iOS lets an app broadcast only with Apple's multicast entitlement,
  which a developer requests from Apple. Without it, `search` fails with an error that says so:
  show it, and let the player type the host's address, or use a server or the relay. Joining by
  address works, and so does hosting: other devices find an iPhone's host by searching.
- **A host with two connections to one network**, such as a Mac on Wi-Fi and Ethernet at once,
  answers each player from the address the player reached (ADR
  [0127](../adr/0127-answering-from-the-address-reached.md)), so either address joins. On Windows
  it still answers from the address its system sends by, and a join to the other times out: join
  at that one, or host on the one players use (`bind` in `arcade_duo`).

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

How the bytes are laid out is the game's: `runtime::NetWriter` and `NetReader` write numbers one
after another and read them back, as `arcade_duo`'s messages do, with a message type first.

## Who decides

The host runs the game and decides what happened; the other players send only what they do. That
keeps everyone in agreement. `Replication` hides the price, a round trip, in two ways: others'
things are shown a moment in the past, moving smoothly between the host's states, and a player's
own actions are predicted. The host also checks what players send, so a changed program can't
cheat: see [Security](security.md).

## Keeping worlds in step

```cpp
#include "dream/runtime/replication.h"

runtime::Replication m_replication;

m_network.initialize(app);
m_replication.initialize(app, m_network);
```

Mark what is sent with `Replicated`. Entities a scene makes on both ends are numbered alike by
name; the host numbers those made later:

```cpp
registry.emplace<runtime::Replicated>(crate);
runtime::Replication::number_by_name(world);
```

`Transform` is sent already. A game's own components need a codec, the same on every end:

```cpp
m_replication.add_component<Flight>(runtime::Replication::k_first_game_type,
    {.write = [](const Flight& f, runtime::NetWriter& w) { w.put(f.velocity); },
     .read = [](runtime::NetReader& r, Flight& f) { f.velocity = r.vec3(); return r.ok(); }});
```

`start_host(tick_rate)` on the host and `start_guest(host_peer)` on a guest, once connected. Then:

| Where | The host | A guest |
|---|---|---|
| Each frame, after `Network::update` | `update(world, seconds)` | `update(world, seconds)`: moves and makes entities to match the host's |
| Each fixed step | `host_apply_inputs(world)`, simulate, `host_send_state(world)` | `guest_step(world, input_bytes)` |

On the host, `on_input(world, peer, bytes)` gets each guest's inputs, one a step. On a guest,
`on_predict(world, bytes, replaying)` applies its own input at once to what it controls
(`controls(world, entity)`), and again, with `replaying` true, after each state from the host, for
the inputs the host hasn't used yet. To make something at once, such as a thrown ball, a guest's
input carries a key from `reserve_spawn_key()`, and `on_predict` calls `predict_spawn` with it
when not replaying; the host makes its own with `Replicated{.owner = peer, .spawn_key = key}`, and
that takes the guest's place. `on_spawn(world, entity, kind)` lets a guest add what the host
doesn't send, such as meshes, to entities it sees for the first time.

`host_restart()` starts a new round: guests jump to the new world rather than see it move there.

```toml
[replication]
send_rate = 30       # States a second.
delay_ms = 100       # How far behind others' entities are shown.
smoothing_ms = 100   # How long a correction to a player's own entities takes to fade.
snap_distance = 4    # Corrections farther than this, in meters, jump.
```

Keep what a guest predicts and what the host does the same code where possible. What the guest
can't foresee, such as a ball hitting a crate it doesn't simulate, is corrected and smoothed;
`stats()` counts corrections and gives the largest.

### Sending each player only what they may see

Every guest gets the whole world by default, so a changed program can show its player everything in
it. For fog of war, cards in a hand or enemies behind walls, the host leaves out what a player may
not see ([ADR 0135](../adr/0135-relevance.md)):

```cpp
using runtime::Relevance;

// Only its owner gets a card in hand; only team 1 gets its scout's view.
registry.emplace<Relevance>(card, Relevance{.rule = Relevance::Rule::Owner});
registry.emplace<Relevance>(flag, Relevance{.rule = Relevance::Rule::Team, .team = 1});
m_replication.set_team(peer, 1);

// Enemies only when in sight of the guest's own unit.
registry.emplace<Relevance>(enemy, Relevance{.rule = Relevance::Rule::Game});
m_replication.is_relevant = [&](const runtime::World& world, runtime::Entity entity,
                                net_transport::PeerId peer) {
    const core::Vec3 eyes = eyes_of(world, peer);
    return runtime::Replication::in_sight(m_physics, eyes, position_of(world, entity), entity);
};
```

| Rule | Sent to |
|---|---|
| `Everyone` | every guest |
| `Near` | guests with a viewpoint within `distance`, or `near_distance`: an entity they own, or the point `set_viewpoint(peer, where)` gives, as their camera |
| `Owner` | the guest that owns it |
| `Team` | guests that `set_team(peer, team)` put on its `team` |
| `Game` | those `is_relevant` says |

A guest always gets the entities it owns. One it may no longer see is removed from its world, and
sent again whole, through `on_spawn`, when it may. Entities without a `Relevance` follow the
settings:

```toml
[replication]
relevance = "near"      # Or "everyone", the default.
near_distance = 40      # Meters.
bytes_per_second = 6000 # Each guest's budget for changes; 0, the default, for no limit.
```

With a budget, a guest's own go first, then the others by `Relevance::priority`, more for nearer
ones; those left out wait and go first later. `stats().hidden` counts what was left out. The
`snapshot` and `null` backends filter; the runtime sends nothing through one that can't, rather than
everything. What the game sends in its own messages is its own to filter.

## Encryption

With a `net_crypto` module that encrypts, `sodium`, the `Network` encrypts every message the game
sends, and the game sees nothing different (ADR [0118](../adr/0118-encrypted-transport.md)):

- When a player connects, the two ends agree on keys for this connection alone, and `Connected`
  comes once they have. A message that was changed, repeated or sent by another connection is
  dropped, and `encryption()->refused()` counts it.
- Every host has an **identity**, a key it shows players. `key()` gives it as 64 hexadecimal digits,
  and hosting logs it.
- A player that knows the identity of the host it wants refuses any other:

  ```toml
  [network.encryption]
  server_key = "3f9c...e1"          # The 64 digits the server logs.
  key_file = "network_key.txt"     # Keep this end's identity between runs, in a user file.
  ```

  Without `server_key`, a player accepts any host and logs its key. That suits a local network,
  where players find each other by a search.
- Each message gains 25 bytes. Searches of the local network aren't encrypted: they say only which
  game a host runs, and its port.
- Both ends must list the same `net_crypto`: a host that encrypts disconnects a player that
  doesn't. A project without one is warned at start that its messages aren't encrypted.

Encryption keeps others from reading or changing a match. It doesn't say who a player is, so anyone
can still join a server. Online services sign players in and hand them a server with its key, which
`Network::set_server_key` then insists on ([Online services](online-services.md)).

## Through a relay

Two players at home can't usually reach each other over the internet: their routers take no
connections from outside. A relay, `dream_relay`, takes connections from both and passes their
messages on (ADR [0123](../adr/0123-relay.md)). The host opens a **room** on it and gets a code of
5 letters and digits; the other players join by the code.

```toml
[network.relay]
address = "relay.example.com"   # Where the game's relay runs.
port = 27100
```

```cpp
// A ticket from online services lets this signed-in player in: request_relay_ticket(), then
// EventKind::RelayTicket with the ticket in event.token.
m_network.set_relay_ticket(event.token);

m_network.host({.address = "relay", .max_peers = 4, .game = "my_game"});
// ... each frame, once the relay gives it: the code to show the other players.
const std::string code = m_network.relay_room();

m_network.connect({.address = "relay:" + code});   // On the other players' side.
```

After that the game sees ordinary peers: `Connected`, messages and `Disconnected`, with every
channel's delivery kept, and `stats()` giving the round trip through the relay. Encryption works
from player to player through it, so the relay can't read or change a match, and a guest that
knows the host's key (from a lobby, below) can insist on it with `set_server_key`.
`relay_problem()` says why the relay refused a player, such as a ticket that ran out or a room
that doesn't exist, or that it was lost.

- A game has at most 15 channels through the relay, which keeps one for itself.
- When the host leaves, the room closes and its guests are disconnected. When it only drops, the
  room waits for it, and it takes the room back by itself (next section).
- The relay runs in a container beside Nakama ([Online services](online-services.md#the-relay)).
- With relays in several regions, the ticket says which to use, and
  `m_network.use_relay(event.match.address, event.match.port)` uses it from the next host or join
  ([Online services](online-services.md#relays-in-several-regions)).

### Playing directly

Most routers let a player's socket reach another player who is sending toward it at the same
time. So a host and a guest that meet on the relay then try to connect directly (ADR
[0134](../adr/0134-direct-connections.md)): the relay tells each the address it sees the other at,
the host sends a few bytes toward the guest, and the guest connects to the host from the socket it
reached the relay on. Within a few seconds they play directly, and the guest leaves the room; or,
where a router lets nothing in, through the relay as before. Nothing changes for the game: the
guest is told to it once that's settled, with the same peer either way.

```toml
[network.relay]
direct = true           # The default. false keeps this player on the relay.
punch_seconds = 3       # How long a guest tries before playing through the relay.
```

- `m_network.direct(peer)` says whether a peer plays directly; `relayed(peer)` stays true for
  peers that came through the relay.
- Playing directly, each player sees the other's IP address, as in most games. With
  `direct = false` on either side, the relay tells neither where the other is.
- A host takes a direct connection only with the token the relay gave its guest, and turns away
  any other. Encryption and the guest's check of the host's key work as through the relay.
- A host through the relay also takes connections on a port the system picks, so a computer's
  firewall may ask about it, as for hosting on the local network.
- Phones on carriers that give a new port for each address, and some offices, can't be reached
  this way: they play through the relay. Neither can two players behind one router whose router
  doesn't send its own address back in; on one network, a search finds the host instead.
- Update the relay before the games: it takes games of the version before, which play through
  it, but a game refuses a relay older than itself.

## When a player drops

Phones lose their connection all the time: a call puts the game in the background, Wi-Fi gives
way to mobile data. A match waits for a player who drops, and takes them back where they were
(ADR [0128](../adr/0128-reconnecting.md)):

- The player's end connects again by itself, to the same host, every second. It checks the host has
  the identity it had, and shows a token the host gave it, encrypted.
- Peers keep their numbers. **Reliable messages** sent meanwhile arrive once, in order, when it's
  back; **unreliable** ones are lost, as on any bad network. Replication sends the whole world to a
  player who comes back, and rollback waits for their inputs.
- A game in a phone's background stops; when it resumes, its end connects again at once, and a
  host's limits and inputs start afresh, blaming no player for what waited
  (`stalled_seconds()`). A host that was stopped opens its port again. A host takes twice as many
  connections as players, so a player's new one gets in while its old one still holds a place.
- After `grace_seconds` without them, both ends get `Disconnected`, as before. Leaving on purpose,
  with `disconnect` or `close`, or a kick, is never a drop: the other end hears it at once.

```toml
[network.reconnect]
grace_seconds = 15      # How long a match waits; 0 lets a player go at once.
silence_seconds = 3     # Nothing heard this long counts as a drop.
retry_seconds = 1       # How often a player's end tries to connect again.
# enabled = false       # Each connection is the transport's own. Both ends must agree.
```

```cpp
for (const runtime::Network::Change& change : m_network.changes()) {
    if (change.kind == runtime::Network::Change::Kind::Waiting) {
        // Pause, or play on: change.peer stays in peers() while it's away.
    } else {
        // Kind::Back: it's here again.
    }
}
if (m_network.waiting(peer)) {
    show(std::format("Waiting for the other player: {:.0f} s", m_network.seconds_left(peer)));
}
```

To try it, `m_network.interrupt(3.0)` drops this device's connections for three seconds, as a phone
leaving its network would; `arcade_duo`'s and `rollback_duel`'s `reconnect` checks do. Through the
relay, a host that drops takes its room back by its key, keeping its code, and its guests join
again; the relay keeps the room for `[relay] host_grace_seconds`.

## Limits on new connections

A host drops floods of new connections before spending anything on them: no key exchange, no
session, no message to the game (ADR [0130](../adr/0130-running-the-services.md)). A player
counts as connecting until the game hears Connected, and it is dropped if that takes too long:

```toml
[network.connections]
attempts_per_minute = 60   # New connections from one address, a minute's worth at once; 0: any.
handshakes = 64            # Players connecting at once; 0: any.
handshake_seconds = 15     # Dropped when connecting takes longer; 0: never.
```

An IPv6 address counts by its first 64 bits, the network a home or a phone is given. Many phones
can share one IPv4 address behind a carrier's NAT, so a server for many players, like the relay,
takes more. Connections a game opens itself are never limited. `m_network.gate()` counts what it
turned away (`turned_away()`) and dropped (`timed_out()`). A game that decides itself when a
player has finished connecting, as the relay does once one asks to host or join, calls
`set_admission(runtime::Network::Admission::ByGame)` and then `admit(peer)`.

## Game versions

Two versions of a game may simulate differently or send what the other doesn't read, so players
play only with their own version (ADR [0129](../adr/0129-game-versions.md)). It is the game's own
version, `runtime::game_version()`, which `project(my_game VERSION 1.4.2)` or a release's tag sets,
unless the project names another:

```toml
[network]
version = "1.4"     # Builds that play together, such as 1.4.0 and a fix only Android needed.
```

- **A search** of the local network finds only hosts of the same version.
- **A host** turns away a player of another version. The player hears `Disconnected`, and
  `version_problem()` says why: "The host plays version 1.4 and this game is version 1.3: update
  this game". This check runs in the reconnecting layer's hello, so it needs
  `[network.reconnect]` on, as it is by default.
- **A relay room** takes only players of its host's version, and `relay_problem()` says why.
- **Matchmaking and lobbies** match only players of one version: see
  [Online services](online-services.md#game-versions).

```cpp
for (const Event& event : m_network.events()) {
    if (event.kind == Event::Kind::Disconnected && !m_network.version_problem().empty()) {
        show(m_network.version_problem());
    }
}
```

`set_version()` gives one end another version, as `arcade_duo`'s `versions` check does with
`[duo] guest_version`. Versions compare as `core::compare_versions` does, dotted numbers with a
prerelease before its release, only to say which side should update.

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

For automatic tests, a game can play both ends in one program, a host and a guest `Network` and
`Replication` each, over `loopback` or over `enet` on `127.0.0.1`, as `arcade_duo`'s checks do with
`[duo] role = "both"`.
A server and its guests can be played the same way: `[duo] role = "server_and_guests"` is a
server and two guests, on the server's modules (ADR 0117). A relay can be in the program too:
`runtime::RelayServer` over a `Network` of its own, as `[duo] run_relay = true` does in
`arcade_duo`'s relay checks.
