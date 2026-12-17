# 0123. A relay for players who can't reach each other

- Status: Accepted
- Date: 2026-12-16

## Context

A player can host a match on the local network (ADR 0114), and dedicated servers host matches on
the internet (ADR 0117). Two players at home can't play each other over the internet without one:
each is behind a router that doesn't take connections from outside, and often behind the carrier's
NAT as well, which no setting at home can open. A lobby of friends (ADR 0122) has the same problem
when no server is free.

A relay solves this for every network: both players connect out to it, and it passes their
messages on. Phase 16's step 7 adds one as its second part.

## Decision

### The relay

`dream_relay` is a program of the engine's own (`tools/relay`), built with `dream_add_game(...
SERVER)`, so `dream_relay_server` runs headless and builds into a container with
`tools/server/Dockerfile` like any game's server. `tools/online/docker-compose.yml` runs it beside
Nakama.

- A **room** has a host and up to `max_guests` guests. A host opens one and gets a **code** of 5
  letters and digits, without letters that look like others (no 0, O, 1, I, L). A guest joins by
  the code.
- The relay **never reads a game's messages**. Encryption (ADR 0118) works from player to player
  above it: the relay sees only who a message is for and how big it is, and a guest can check the
  host's key as with any host. So the relay lists no `net_crypto` module.
- **Limits**: players at once, rooms, guests per room, the seconds a connection may stay silent
  before saying whether it hosts or joins, and `[network.limits]` on what each player sends
  (ADR 0121), set several times higher than a game's own since a host sends for all its guests.
- When the host leaves, the room closes and its guests are disconnected. A host can disconnect a
  guest through the relay.

### Tickets

Only signed-in players who aren't banned use the relay. Online services give a **ticket**:
`<player>.<expiry in ms>.<HMAC-SHA256 of the two, in hexadecimal>`, signed with a secret the relay
and the services share, good for two minutes. The relay checks the signature and the expiry; it
needs no connection to the services and never sees a player's session.

- Nakama's module signs them in the `dream_relay_ticket` RPC, with `DREAM_RELAY_SECRET` from its
  runtime environment, and refuses banned players.
- `local` signs them with `[online_services.local] relay_secret`.
- A relay with an empty `[relay] secret` lets anyone in, with a warning: for trying things on one
  machine only.

The engine gains SHA-256 and HMAC-SHA256 in `core`, checked against FIPS 180-4 and RFC 4231's
vectors, and a comparison in constant time.

### The wire

Over the relay's transport, channel 0 carries the relay's own messages, reliably: `Host`, `Join`,
`Room`, `Joined`, `Refused` (with the reason, which the player is shown), `GuestIn`, `GuestOut`
and `Kick`, each with a version, so an old game and a new relay say so rather than misread each
other. A game's channel c is the relay's channel c + 1, with its delivery kept. A host's messages
start with the guest they are for, 4 bytes, and the relay's messages to the host with the guest
they are from; a guest's carry only the game's bytes. So a game has at most 15 channels through
the relay.

### The runtime

`runtime::RelayTransport` wraps the transport backend, under the simulated network and the
encryption, which therefore apply through the relay as anywhere. `Network` always has one, and
`[network.relay]` says where the relay is (`address`, `port`, 27100 by default). A game:

- calls `Network::set_relay_ticket` with the ticket from `OnlineServices::request_relay_ticket`
  (`RelayTicket` event);
- hosts with the address `"relay"`, and reads the room's code from `relay_room()` once the relay
  gives it;
- connects to `"relay:<code>"`.

Peers through the relay are numbered from `0x40000000`, so they never meet the transport's own; a
host's guests are peers like any other, and the rest of the game doesn't know the relay is there.
`relay_problem()` says why the relay refused a player or was lost. `runtime::RelayServer` is the
relay's side, over a `Network`, so tests run both in one program.

### Lobbies

`OnlineService::start_lobby_on_relay(room, host_key)` starts a lobby on its owner's room: every
member gets `MatchFound` with `match.relay`, the room, and the owner's key in `server_key`, and
joins the room checking the key. Nakama's module and `local` do it; a game decides when, and
`arcade_duo` does it when `start_lobby` finds no free server.

### `arcade_duo`

The menu gains **Host online**: the player signs in, gets a ticket, opens a room and is shown its
code. The address field takes a room's code as well as an address, and **Join** joins the room.
"With a friend" falls back to the relay when no server is free.

- `dream_arcade_duo_relay_check`: a host and a guest in one program, with a relay in it, under 75
  ms, 10 ms of jitter and 5% loss: the host opens a room, the guest joins by its code, and both
  play.
- `dream_arcade_duo_relay_lobby_check`: two players become friends and meet in a lobby; with no
  server, the owner opens a room and starts the lobby on it, and the other joins.
- CI builds the relay's container and runs both through Nakama and it, and runs
  `tools/online/test_module.py`, which tests the Lua module's RPCs against Nakama, the tickets'
  signature among them.

Unit tests cover tickets, codes, rooms, refusals and their reasons, a host disconnecting a guest,
a room closing with its host, silent connections, and both sides against broken and hostile
messages.

## Consequences

- Any two players can play over the internet with one relay, at the cost of its bandwidth and of a
  longer path between them than a direct one.
- The relay can't cheat or read players' messages; a changed relay can only drop or delay them,
  which encryption shows as a lost connection.
- One relay process holds up to 4,095 players, ENet's limit; more need more relays, which a game
  would hand out as matchmaking hands out servers.
- Connecting players directly first, through NAT hole punching, and falling back to the relay, is
  later work: the relay is the part that always works.
