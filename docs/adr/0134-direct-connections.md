# 0134. Players connected directly through the relay's addresses

- Status: Accepted
- Date: 2026-12-20

## Context

ADR 0123's relay lets players behind home routers play: both connect out to it, and it passes
every message on. That costs a relay's bandwidth for every match a player hosts, and adds the trip
to the relay and back to every message. Most routers, though, let a packet in from an address the
player's own socket has just sent to, and keep the same public port for that socket whoever it sends
to. Two players who learn each other's public address and port can then each send toward the other
and meet directly: hole punching. Issue #130 is done when two phones on different networks connect
directly where their routers allow it, and through the relay where they don't.

The roadmap planned to exchange addresses over Nakama's realtime socket (ADR 0133). The relay sees
both players' public addresses already, as they reach it, and every room has one, including those
joined by a code typed in, with no lobby or Nakama.

## Decision

### The relay tells each player where the other is

The relay's wire goes to version 4. Host and Join say whether the player allows a direct
connection. When a guest joins a room and both allow it, the relay sends the host, in GuestIn, and
the guest, in Joined, the address and port it sees the other at, with a random 32-bit **token** for
the pair. Otherwise the address is empty. A guest that couldn't connect directly sends Relayed,
which the relay passes to its host with the guest's number.

The relay still takes players of version 3, which say and hear none of it, so relays update first
and games after. A version-4 game refuses a version-3 relay, as before.

### The relay's player connects directly below everything else

`RelayTransport`, under the simulation and the encryption, does it all, so the game, replication,
reconnecting and encryption see the same peers as before:

- A host through the relay with `[network.relay] direct = true`, the default, also hosts on its
  transport, on a port the system picks, on 127.0.0.1 alone when the relay is on this device. It
  reaches the relay from that socket, so the address the relay sees is the one guests connect to.
- A guest that joins is told to the host's game only once the pair has settled. The host sends a
  byte toward the guest's address every 0.1 seconds with the transport's new `punch()`, which opens
  its router to the guest. The guest connects to the host's address from the socket it reached the
  relay on, with the token, which ENet carries in its connect data and the host reads from the
  new `Event::token`.
- When the guest's connection comes through within `punch_seconds` (3), both ends report the
  peer they already had as Connected, with its real address, and the guest leaves the room. A host
  takes a direct connection only with a waiting guest's token, once, and turns away any other.
- When it doesn't, the guest gives up, says Relayed, and both play through the relay as before. A
  host that hears nothing for `punch_seconds` plus 10 seconds plays through the relay too.
- A direct guest stays when the host loses the relay. A direct connection that drops is a drop
  like any other: reconnecting brings the guest back through the relay, where it punches again.
- `Network::direct(peer)` says which way a peer plays; `relayed(peer)` stays true for peers that
  came through the relay.
- The host's `ConnectionGate` sees direct connections as it sees any, limited per address and
  counted as connecting until the encryption's handshake admits them.

Encryption is unchanged, and so is a guest's check of the host's key: a direct connection is just
another way to the same host.

### What the transport gains

`TransportBackend::punch(address, port)` is optional, failing by default. `enet` sends one byte
from its host's socket: shorter than any ENet header, so ENet at the other end drops it unread.
`ConnectDesc::token` and `Event::token` carry a number from a connection to its host's Connected
event. `ConnectionGate` passes `punch` on.

### What it shows

A direct connection shows each player the other's IP address, as most games' direct connections
do; through the relay neither sees it. `direct = false` keeps a player's address from the other,
and from the relay's answer: the relay offers a pair a direct connection only when both allow it.

## Consequences

- Where both routers keep a port per socket, players play directly a round trip after joining,
  and their messages no longer cost the relay anything. Where either gives a new port to each
  address, as some phone networks and offices do, they play through the relay after
  `punch_seconds`, as before.
- Two players behind one router reach each other directly only if it sends packets for its own
  public address back in. Players on one local network can find each other with a search instead.
- Checks: unit tests over an internet in memory with routers of both kinds, a player with
  `direct = false`, strangers with no token, a guessed one and a used one, drops while punching,
  and a version-3 guest; `arcade_duo`'s `relay_direct` check plays a match that goes direct on
  127.0.0.1, and the other relay checks keep `direct = false`, as do CI's through the relay's
  container, where the relay sees Docker's gateway for both players.
- Not yet checked: two phones on different networks, which needs a relay on the internet (#127's
  other half), and phones on one Wi-Fi with the relay on a computer, which needs its firewall to let
  UDP in.
