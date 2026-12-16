# 0120. Rollback: `net_rollback`, fixed-point numbers, and a duel that rolls back

- Status: Accepted
- Date: 2026-12-15

## Context

Online play so far (ADRs 0114, 0115, 0117 to 0119) has a host or server that owns the world and
sends it to the players. A player sees their own actions at once, by prediction, and the others' a
little in the past. That suits most games, but fighting games and other fast games between two or a
few players need more: each player must see the other's moves as early as possible, and both must
see the same fight, to the frame.

Those games use rollback. Every player's program runs the whole game from every player's inputs,
and only inputs are sent. A program doesn't wait for the others' inputs: it guesses that each
player still does what they last did, and when an input arrives that differs from the guess, it
loads the state from before that input and plays the frames since again, all within one frame.

Phase 16's plan named it `net_replication: rollback`. But `net_replication`'s methods assume a host
whose world states go to guests (`host_add_state`, `guest_read`), and rollback has no such world:
every program is equal, and states are never sent. Forcing it in would make both models awkward.

Rollback needs the game to be deterministic: the same state and inputs give the same next state on
every machine. Floats don't promise that across compilers and processors (fused multiply-adds,
other instructions and orders), so a game that plays between a PC and a phone needs another kind of
number.

## Decision

### An interface for rollback

A new interface, `net_rollback`, in `interfaces/net_rollback`. A `RollbackBackend` keeps every
player's inputs, decides when to go back, and turns inputs into messages and back. It knows nothing
of the game's state or the network.

- **`start`** begins a session of two to eight players at frame 0, with an input delay, the most
  frames to play on guesses, and how often to compare checksums.
- **`advance`** takes this player's input for the next frame, used `input_delay` frames later, and
  gives the requests that play it: a `Load` of a saved frame when an input differed from its guess,
  the frames since played again (`replaying`), then the frame itself, each with every player's
  input, real or guessed. It counts a wait instead when this program is `max_prediction` frames
  past the others' inputs.
- **`saved`** gives the checksum of each state the runtime saved.
- **`read`** and **`write`** carry a player's messages: this player's inputs from the first the
  other lacks, what this player has of theirs, its frame, how far ahead of the other it judges
  itself, and the newest confirmed checksums.
- **`frames_ahead`** says how far this program runs ahead of a player. Each program compares its
  frame with the newest the other's messages said, which is late by the time a message takes; they
  swap what they found, and half the difference is how far apart they are, with the delay cancelled
  out, so no clock or round-trip time is needed.
- **`confirmed_checksum`** and **`confirmed_frame`** say what can no longer change: a state whose
  every earlier input is known. Checksums of such states are compared between players, and
  `stats().desyncs` counts those that differ, with the first frame that did.

### Backends

- **`inputs`**: every message carries all the inputs the other player hasn't confirmed, up to 128,
  so a lost message costs only a later arrival; messages are sent unreliably, once a step. A guess
  is the player's newest known input. A guess played and then contradicted sets the frame to go
  back to, and the checksums of the states after it are dropped until they are played again, so a
  stale one is never compared. Inputs are kept from the older of the next frame to play and the
  newest frame everyone's inputs are known for, since a player's inputs may arrive ahead of both.
- **`null`**: rollback isn't available; a game plays alone.

### The runtime's Rollback

`runtime::Rollback` connects a backend and a `Network`. The game gives it three functions:
**`on_save`** writes its state with a `NetWriter`, **`on_load`** reads it back, and **`on_advance`**
plays one frame from every player's input, told the frame and whether it is played again, so sounds
and effects start only the first time. Each fixed step, **`step`** plays the next frame with this
player's input, loading and playing again first when a guess was wrong, and sends this player's
messages on channel 1, unreliably. It keeps the last `max_prediction + 2` states, enough for the
furthest it can go back. A program more than one and a half frames ahead of another skips a step,
at most one in six, so neither keeps the other guessing. Settings, in `[rollback]`: `input_delay`
(2), `max_prediction` (8) and `checksum_interval` (10). A player who leaves sets `disconnected`.

Starting a match is the game's: who plays which number, and when frame 0 starts. In the sample the
host sends a start message when the other player connects, and both start; the one that starts later
is caught up by pacing.

### Fixed-point numbers

`core::Fixed` is a number with 16 bits after the point in 32 bits, from about -32768 to 32767 in
steps of 1/65536, with integer arithmetic only: the same on every machine. It has the arithmetic
operators, comparisons, `abs`, `min`, `max`, `clamp` and `sqrt`, and conversions from integers and
ratios, and from floats for constants. `core::FixedVec2` holds two, and
`core::DeterministicRandom`, xorshift32, gives random numbers a state can keep. They are in core,
beside the other math types, rather than an in-house library: games use them directly, and those
libraries serve backends and are frozen (ADR 0022). `NetWriter` and `NetReader` write and read
`Fixed` numbers.

### The sample and its checks

`samples/rollback_duel` is a duel for two players: each moves, jumps and punches, a punch that
lands takes 8 to 12 health, chosen by the fight's random numbers, and a round ends when one fighter
falls. Its state is integers and `Fixed` numbers, drawn with untextured sprites. One player hosts
and the other joins, by a search of the local network or an address, as in `arcade_duo`, or one
practises alone.

Its checks play both players in one program, scripted with buttons chosen from the frame and the
player alone, under 150 ms a round trip and 5% loss: `dream_rollback_duel_loopback_check` through
memory and `dream_rollback_duel_enet_check` over ENet, encrypted. Each must go back and play again
(`rollbacks` above 0), compare checksums with no difference, and end with both fights alike at frame
900 (`same_state=yes`). `dream_rollback_duel_desync_check` makes one player's fight drift from frame
300, as a game that isn't deterministic would, and expects the checksums to find it.

## Consequences

- Games where both players must see each other early, such as fighting games, can play online, and
  each player's own moves show at once, with no host to favour.
- The game must be deterministic, which rules out the engine's physics for what rolls back: Jolt and
  Box2D can't save and load their worlds through the physics interfaces, and Jolt is built without
  its cross-platform determinism. Physics in rollback is left for later: Jolt's state recorder and
  `CROSS_PLATFORM_DETERMINISTIC`, behind a setting.
- A frame may be played many times in one step (about four, at 150 ms), so a frame must be cheap,
  and saving and loading the state too.
- Players connect directly. Over the internet that needs an address both can reach, until the relay
  of step 7; matchmaking for rollback matches comes with it.
- A desync is found and reported, not repaired: a game that isn't deterministic must be fixed.
- Spectators, and more than two players in the sample, are left for later; the interface and the
  runtime take up to eight.
