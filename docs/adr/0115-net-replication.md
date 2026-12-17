# 0115. Keeping worlds in sync: the net_replication interface

- Status: Accepted
- Date: 2026-12-15

## Context

`net_transport` (ADR 0114) moves packets. In the first step, `arcade_duo` sent its own pictures of
the world twenty times a second, and the guest showed the latest one: crates jumped from picture to
picture, and a guest's throw appeared a round trip after the tap. Every game that plays online
needs the same things done better: sending what changed rather than everything, showing others'
things moving smoothly despite late and lost packets, and showing a player's own actions at once.

Phase 16's plan has a host that owns the world, which suits the engine's games: one physics world
runs, on the host, and guests never disagree with it for long.

## Decision

### The interface

`interfaces/net_replication`, namespace `dream::net_replication`. A `ReplicationBackend` turns
states of the world and inputs into messages and back; it knows nothing of the ECS or the network.

- A **`WorldState`** is a host tick's entities, each with an id, the peer that owns it, the key a
  guest made it with, a kind, and its components as bytes. Only the runtime knows what the bytes
  mean.
- On the host, **`host_add_state`** keeps a history of states; **`host_write_state`** writes the
  newest for one guest, as a delta from the newest state that guest has confirmed; **`host_read`**
  reads a guest's inputs; and **`host_applied`** says which of them the game has used, which the
  next states tell the guest.
- On a guest, **`guest_read`** reads a state and confirms it in the next input message;
  **`guest_sample`** gives the two stored states around a moment, and how far between them it is;
  **`guest_write_input`** writes an input; and **`guest_pending_inputs`** gives the inputs the host
  hasn't used yet.
- **`host_restart`** starts a new epoch, for a new round: every guest gets the next state whole,
  and drops what it had.

### Backends

- **`snapshot`**: states as deltas, by entity and component, from the confirmed one, with whole
  states when the guest has confirmed none still in the history, or after a restart. Numbers are
  varints. Inputs go in every message with the previous ones, up to `replication.input_copies` (16
  by default), so one that is lost arrives with the next. The history keeps `replication.history`
  states (64 by default).
- **`null`**: replication isn't available; a game plays alone.

### The runtime's Replication

`runtime::Replication` connects a backend, a `Network` and a `World`. Entities with a
**`Replicated`** component are sent; `Transform` is registered, and a game registers its own
components with a codec: how to write and read them, and optionally how to blend two. Entities a
scene makes on both ends are numbered alike with `number_by_name`; those made later are numbered by
the host.

- **The host** applies each guest's inputs one a fixed step, as the guest made them, through
  `on_input`; inputs that arrive together wait a step or two, and more than a twelfth of a second's
  worth catch up. It then simulates, and `host_send_state` sends a state every
  `tick_rate / replication.send_rate` steps (30 a second by default), unreliably, on channel 1.
- **A guest** shows others' entities `replication.delay_ms` (100 by default) behind the newest
  state, blending between the two states around that moment, so a lost state or two is never seen.
  Its playback runs at the host's pace and eases toward its target, so states that come early or
  late don't jerk it.
- **What a guest controls**, its own entities, it predicts. Each fixed step `guest_step` sends its
  input and runs `on_predict` at once; an entity it makes, with a key from `reserve_spawn_key`, is
  shown immediately and takes the host's place when the host's version arrives. On each new state,
  its entities are put where the host had them, the inputs the host hasn't used are run again
  through `on_predict`, and the difference from where they were shown fades over
  `replication.smoothing_ms` (100 by default); one farther than `replication.snap_distance` (4 m)
  jumps. An entity the host never made, once the host has used the input that made it, is removed.

Prediction is only of what a player controls: others' entities are always the host's, shown a
little in the past. That is enough for the engine's games, where players throw, shoot or drive, and
avoids running the physics on guests.

### The sample

`arcade_duo` moves onto it. The host replicates its crates and balls with a `Flight` component, a
ball's velocity; a guest's throw is an input, its ball is predicted on a simple flight with gravity
and bounces off the ground and the box bodies where the guest shows them, crates included, and the
host's ball takes over. (Before December 2026 the flight bounced off the ground alone, and a ball
flew through a crate the guest saw, which fell when the host's picture of it arrived.) Scores, hits and restarts stay the
game's own reliable messages; a restart is a new epoch. Its checks, at 150 ms round trips and 5%
loss over loopback and ENet, require the guest's crates to settle where the host's are and the
guest's balls to be taken over by the host's. The state stream is about 7 KB a second.

## Consequences

- Games list `net_replication = ["snapshot", "null"]` next to their transport. Without it, they
  play alone, as without a transport.
- What a guest predicts and what the host does must agree, or every state corrects it: the game
  keeps both in its own code, as `arcade_duo` keeps a ball's throw speed in one place. Corrections
  the guest can't foresee, such as how a crate a ball hit falls, are smoothed, and counted in
  `Replication::Stats`.
- A guest's input is applied by the host a round trip after the guest made it, and a little more
  while inputs wait to be spread out: a host's view of a guest is that far behind. Rewinding the
  host's world to judge hits as a guest saw them is not done.
- Interest management (sending each guest only what is near it) waits for a game with a world big
  enough to need it.
