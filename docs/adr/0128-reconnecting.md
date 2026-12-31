# 0128. Reconnecting to a running match

- Status: Accepted
- Date: 2026-12-18

## Context

On a phone, connections drop all the time: a call or a notification puts the game in the
background, and iOS then suspends it with its sockets; Wi-Fi gives way to mobile data, and the
phone's address changes; a train goes through a tunnel. Until now any of these ended the match:
the transport reported the peer Disconnected, replication and rollback stopped, and the player who
dropped was out with nothing to come back to.

A versus game on phones needs the match to wait for a player who drops, for a while, and to take
them back where they were (issue #125, the first gap of "Keeping matches going on phones" in the
versus online release).

## Decision

### Sessions above the encryption

A new layer, `ReconnectingTransport`, wraps the network's transport on top of everything else:
`ReconnectingTransport(EncryptedTransport(SimulatedTransport(RelayTransport(backend))))`. Network
builds it from `[network.reconnect]`, on by default.

- When a player connects, the host gives them a **session**: a random 16-byte token
  ([ADR 0139](0139-secrets-and-untrusted-sizes.md)), sent only over
  the connection, so encrypted whenever the network encrypts. The host's game hears Connected only
  then, and the player's when the host's welcome arrives.
- Peers keep **numbers of the layer's own**, which stay the same across connections. The
  transport's own peers underneath change with each connection.
- **Reliable messages are numbered** on each channel, and kept until the other end confirms them.
  Each end confirms what it received about four times a second while there is something to
  confirm, and at least every quarter of `silence_seconds`, so a quiet link stays alive.
- **A drop** is the transport's Disconnected without a goodbye, or nothing heard for
  `silence_seconds` (3 by default). The game then gets a `Change` of kind **Waiting** for the peer,
  which stays in `peers()`. Reliable messages to it are kept, and unreliable ones are lost, as on
  any bad network.
- **The player's end connects again**, to the same address, every `retry_seconds`. It shows its
  token and what it received on each channel. The host puts the new connection where the old one
  was, and both ends send again what the other didn't get: none comes twice, none is lost. Both
  ends then get **Back**.
- With encryption, the player's end **expects the host's identity** to be the one it had
  (`EncryptedTransport::connect_expecting`). Another host at the same address can't take the
  player's session or its messages.
- **After `grace_seconds`** (15 by default) with the peer still away, both ends get
  Disconnected, as before. A player that shows up later with its token is told the host no longer
  knows it.
- **A device that was stopped**, as Android stops a game in the background, reconnects on its
  first update, without waiting for another silence. Its socket may hold old messages, which would
  otherwise reset the wait.
- **A host that was stopped** closes its port and opens the same one again, with every player away
  until they connect again. Its old connections, dead without a word, and tries its players had
  given up, still waiting in its socket, otherwise filled its places for seconds and turned away
  the tries that counted; and a phone may have closed the socket. If the port doesn't open, it is
  tried again every `retry_seconds`. A relay keeps the room of a host that was stopped, so a host
  on the relay takes that back instead.
- **A host takes twice as many connections** as it has players, and keeps the player limit itself.
  A player's new connection then gets in while its old one, dead without a word, still holds a
  place in the transport. A new player still finds the match full while one is away.
- **Leaving on purpose** isn't a drop: `disconnect` and `close` send a goodbye first, and the other
  end gets Disconnected at once. Kicks, bans and anti-cheat disconnects stay immediate. ENet drops
  the messages it hasn't handed over when it reads that the other end disconnected, so closing
  waits for the goodbye to be answered before it says so, a quarter of a second at most: without
  that, quitting a game always looked like a drop, and the others waited for nothing.

Each message gains a byte for its kind, and a reliable one 1 to 10 more for its number. Both ends
must agree on `enabled`.

### What games see

`Network::changes()` lists the Waiting and Back of the last update. `Network::stalled_seconds()`
says how long this device itself was stopped before the last update. The network's limits then
start again, and `Replication` drops the guests' inputs that piled up meanwhile without reporting
them to `anti_cheat`, since a host back from the background isn't a speed hack. `waiting(peer)` and
`seconds_left(peer)` give a countdown, and `relayed(peer)` replaces asking the relay with a number
it no longer knows. `Network::interrupt(seconds)` drops this device's connections for checks, as a
phone losing its network would.

Nothing above the network had to change:

- **Replication** sends states unreliably as changes from what each guest confirmed. When the
  confirmed state is gone from the host's history, it sends the whole state, so a player who comes
  back gets the world as it is now.
- **Rollback** plays no further ahead than `max_prediction` frames without the other player's
  inputs, so the fight waits by itself and goes on when inputs arrive. The checksums stay alike.

### Relay rooms outlive a host's drop

Through the relay (ADR 0123), the player's end joins the room again by its code like any guest. A
host that drops would close its room, so the relay now keeps it for `host_grace_seconds` (30 by
default):

- When it opens a room, the relay gives the host a random **room key** with the code, and the relay
  protocol becomes version 2.
- If the host's link drops, the relay lets its guests go and keeps the room. Guests that join
  meanwhile are told the host dropped for a moment, and try again.
- The host's `RelayTransport` connects again every second for up to a minute, and **takes the room
  back** by its code and key. No ticket is needed for that, since one may run out during the drop.
  The code stays the same, so guests join again and their sessions continue.
- A room whose host doesn't come back in time closes.

The relay's own `Network` runs with `[network.reconnect] enabled = false`: players' sessions run
from player to player through it, and `RelayServer` warns otherwise.

### Settings

```toml
[network.reconnect]
enabled = true          # Both ends must agree.
grace_seconds = 15      # 0 lets a dropped peer go at once, as before.
silence_seconds = 3
retry_seconds = 1
most_unconfirmed = 1048576   # Bytes kept for a peer; one further behind is let go.

[relay]                 # The relay program's.
host_grace_seconds = 30
```

## Consequences

- A dropped player comes back to the same match, with the same peer number, within 15 seconds by
  default. `arcade_duo` and `rollback_duel` show a countdown. `arcade_duo` says the other player
  didn't come back when the wait runs out.
- On two Android phones (a Galaxy A52s hosting, a Redmi Note 10S joining), `arcade_duo`'s match
  went on through four trips to the home screen of 6 seconds each, two by each phone. The player's
  end was back 0.2 to 0.3 seconds after it resumed. After the host's trips, the guest was back
  within 0.6 seconds of the host resuming.
- A player's first frames after resuming can still reach the host on the old connection just
  before it connects again. The host then hears Back, Waiting and Back within a fifth of a second.
- Checks drop a player for 3 seconds in the middle of a match at 75 ms and 5% loss:
  - `dream_arcade_duo_reconnect_check`: the guest's network drops, over loopback.
  - `dream_arcade_duo_reconnect_host_check`: the host's own network drops, over ENet.
  - `dream_arcade_duo_relay_reconnect_check`: the guest's network drops, through the relay.
  - `dream_rollback_duel_reconnect_check`: rollback, with the fight still alike at frame 900.

  In each, the match goes on and both worlds end alike. Unit tests cover loud and silent drops,
  the grace period, leaving on purpose, a host's own drop, a relay room taken back by its key and
  refused another key, and hostile messages to both ends.
- A changed wire: games and servers of this version don't talk to older ones, with reconnecting on
  or off. The relay protocol's version is 2.
- `relay()->relayed(peer)` now takes the transport's own peer numbers. Games should use
  `Network::relayed(peer)`.
- Tests that feed a network one-sided messages, below sessions, turn reconnecting off.
- On an iPhone 11 with iOS 27.2.1, a guest sent to the background for 9.5 seconds was back 0.2
  seconds after it resumed. With the phone as the host, stopped for 9 and 13 seconds, its guest was
  back about 1.2 seconds after it resumed. Before the host opened its port again, that took 14.2
  seconds of the 15 of `grace_seconds`, and on a Mac a host stopped for 12 seconds lost its player.
