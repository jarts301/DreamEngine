# Rollback: fights that stay in step

Rollback keeps two to eight players' games alike by sending only their inputs. Every player's
program runs the whole game. It plays each frame at once, guessing that the other players still
press what they last pressed, and when an input arrives that differs from the guess, it goes back
to the frame of that input and plays the frames since again, before the next picture. A player's
own moves show at once, and the others' as early as the network allows.

It suits fighting games and other fast games between a few players. Games with a host or a server
that owns the world, such as the arcade in `arcade_duo`, use [replication](networking.md) instead.
The design is in [ADR 0120](../adr/0120-rollback.md), and `samples/rollback_duel` is a duel that
uses it.

## Adding rollback

List a backend, with the network's:

```toml
[modules.windows]
net_transport = ["enet", "null"]
net_crypto = ["sodium", "null"]
net_rollback = ["inputs", "null"]

[rollback]
input_delay = 2         # Frames between pressing a button and seeing it.
max_prediction = 8      # Frames played on guesses before waiting for the others' inputs.
checksum_interval = 10  # Frames between checksums compared, to find a game that isn't deterministic.
```

`inputs` sends each player's inputs to the others; `null` has no rollback, for a build that plays
alone. Then give a `runtime::Rollback` the game's state and its rules:

```cpp
runtime::Network m_network;
runtime::Rollback m_rollback;

// In on_start:
m_network.initialize(app);
m_rollback.initialize(app, m_network);
m_rollback.on_save = [this](runtime::NetWriter& writer) { m_fight.save(writer); };
m_rollback.on_load = [this](runtime::NetReader& reader) { return m_fight.load(reader); };
m_rollback.on_advance = [this](std::uint32_t frame,
                               std::span<const std::vector<std::byte>> inputs, bool replaying) {
    m_fight.advance(inputs);           // inputs[player]: each player's input for this frame.
    if (!replaying) {
        play_sounds();                  // Only the first time a frame is played.
    }
};
```

Once the players are connected, start the match with each player's peer, in an order every program
agrees on, and this program's player among them:

```cpp
// The host is player 0, and the player who joined player 1.
const std::array<net_transport::PeerId, 2> peers{0, other_peer};   // 0 for this program.
m_rollback.start(peers, 0);
```

Then every frame, after the network, read the others' messages, and every fixed step, play the next
frame with this player's input:

```cpp
// on_update:
m_network.update();
m_rollback.update();

// on_fixed_update:
const std::byte buttons{read_buttons()};
m_rollback.step(std::span<const std::byte>(&buttons, 1));
```

`step` returns false when it waited instead: this program was too far past the others' inputs, or
ran ahead of them and skipped a step so they catch up. Draw the game from its state every frame as
usual. When a player leaves, `disconnected()` is true.

`start` saves the state as frame 0, so make the starting state first. Who starts when is the game's
to say: `rollback_duel`'s host sends a message when the other player connects, and both start; the
later one is caught up by pacing.

## Inputs

An input is the game's own bytes, one for each player each frame. Keep it small: buttons as bits of
a byte, as the duel does, or a byte for a stick's direction. Before a player's first input arrives,
and in the first `input_delay` frames, a player's input is empty: treat it as nothing pressed.

Send what is held, not what was pressed: "punch is down", not "punch was pressed". The game finds a
press by comparing with last frame's buttons, which it keeps in its state, so a guess of "still
held" is right far more often than a guess of "pressed again".

## Keeping the game deterministic

Every program must make the same next state from the same state and inputs, or the fights drift
apart. What rolls back must follow these rules:

- **Numbers:** integers, or `core::Fixed`, a number with 16 bits after the point whose arithmetic
  is the same on every machine. Floats can differ between a PC and a phone. `Fixed::from_int(3)`,
  `Fixed::ratio(3, 2)` and, for constants, `Fixed::from_float(0.75)` make them; `core::FixedVec2`
  holds a position. Convert to floats only to draw.
- **Randomness:** a `core::DeterministicRandom` in the state, saved and loaded with it. Never
  `rand`, `std::random_device` or the clock.
- **Time:** the frame, never the clock or the frame time.
- **Order:** go through things in an order that doesn't depend on addresses or hashing: arrays and
  sorted containers, not `std::unordered_map`.
- **Everything in the state:** whatever a frame reads must be saved and loaded, or a frame played
  again starts from something else. The engine's physics can't be saved and loaded yet, so a game
  that rolls back does its own movement and collisions.

What doesn't roll back, such as sounds, particles and the camera, can use anything.

`checksum_interval` finds mistakes: the checksums of states every program has confirmed are
compared, and `stats().backend.desyncs` counts those that differ, with `first_desync` the first
frame. A game whose checksums differ isn't deterministic; nothing repairs it.

## Settings

- **`input_delay`** (2): frames between pressing a button and its frame. Each hides a frame of the
  network's delay, so fewer guesses are wrong and fewer frames are played again, but the game
  answers later. Two is about 33 ms, which players rarely notice.
- **`max_prediction`** (8): frames played on guesses. Beyond it the game waits for the others'
  inputs, rather than go back further. Raise it for slow networks, at the cost of longer rollbacks.
- **`checksum_interval`** (10): frames between checksums compared; 0 compares none.

## Saving and loading quickly

A frame may be played several times in one step, about four times at 150 ms a round trip, so a
frame must be cheap, and saving and loading too. Rollback keeps `max_prediction + 2` saved states.
Write only what changes, as numbers, with `NetWriter::put`; `put(Fixed)` and
`NetReader::fixed()` carry fixed-point numbers.

## Testing

Try the game on a worse network with `[network.simulate]`: `latency_ms = 150` adds 150 ms to each
round trip, and `loss = 0.05` loses 5% of the messages each way. A check that plays both players in
one program, as `rollback_duel`'s do, simulates on both ends, so it halves those numbers for the
same network between them. `stats()` says how often a program went back, how many frames it played
again, how often it waited and how many checksums it compared.

The duel's checks script both players with buttons chosen from the frame and the player alone, so
they play the same fight however the network delays it, and compare both programs' checksums at
frame 900. One of them makes a player's fight drift on purpose, to check the checksums find it.

## Cheating

`inputs` refuses inputs and checksums for frames further ahead than an honest program can be, and
`stats().backend.refused` counts them. With `anti_cheat` listed, a `runtime::AntiCheat` that
watches the `Rollback` reports those, and desyncs, about the player who sent them
([Security](security.md)). Desyncs score nothing by default: they are as often a game that isn't
deterministic as a cheat.

## Not yet

- Physics in rollback: the physics interfaces can't save and load their worlds, and Jolt is built
  without its cross-platform determinism.
- Matchmaking and a relay for rollback matches over the internet: players connect directly, by a
  search of the local network or an address.
- Spectators.
