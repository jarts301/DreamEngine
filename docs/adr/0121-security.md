# 0121. Security: network limits, inputs at the game's speed, `anti_cheat`, and an authoritative arcade

- Status: Accepted
- Date: 2026-12-16

## Context

Online play so far (ADRs 0114, 0115, 0117 to 0120) keeps a match in sync and its traffic private,
but trusts every player's program. A changed program could:

- flood a host or server with messages, or send one huge message, to slow it for everyone;
- send its inputs faster than the game steps (a speed hack), which the host's catch-up for late
  inputs would apply;
- send inputs no honest program makes: a ball thrown from across the room, faster than any throw,
  or with numbers that aren't numbers;
- in rollback, send inputs for frames far ahead, to fill the other program's memory or change
  what it guesses, or play a different game.

Encryption (ADR 0118) stops others on the network from reading or changing messages, but not a
player who changes their own program. The only defence against that is a host or server that
checks what each player sends: server authority. The engine can check what is the same in every
game (sizes, rates, timing); what an input may do belongs to each game.

## Decision

### Limits on what each player sends

The runtime's `Network` limits what each peer sends a host, under `[network.limits]`:
`messages_per_second` (300 by default), `bytes_per_second` (256 KB) and `largest_message` (64 KB),
each 0 for no limit. Each peer has an allowance that refills each second, like a token bucket with a
second's capacity, so bursts up to a second's worth pass. Messages over a limit are dropped before
the game sees them, counted in `refused()`, logged, and reported at most once a second per kind.
The limits apply only when hosting: a guest trusts its host's messages as before. The defaults are
well above what `arcade_duo`'s honest players send, which none of its checks limits.

### Inputs at the game's speed

The runtime's `Replication` host already applied late inputs in a catch-up. It now gives each guest
a credit of about one input a step, up to a second's worth: a guest whose inputs were held up by
the network catches up within that second, and one that sends more inputs than the game steps runs
out of credit. Inputs beyond a backlog of a second or twice what may wait are dropped, oldest
first, and reported as `TooManyInputs` at most once a second. `Stats` counts `inputs_dropped`.

A game checks each input in `on_input` and calls `reject_input(peer, why)` for one it refuses, which
reports `InvalidInput` and counts `inputs_rejected`.

Rollback's `inputs` backend refuses inputs and checksums for frames further ahead than an honest
program can be (twice the input delay plus the most frames to play on guesses, and 8 frames' slack),
counted as `refused`. The runtime's `Rollback` reports them as `TooManyInputs`, and desyncs as
`Desync`, at most once a second per player.

### An interface for deciding

A new interface, `anti_cheat`, in `interfaces/anti_cheat`: an `AntiCheatBackend` takes reports
(`Report{player, kind, count, detail}`, with kinds `TooManyMessages`, `TooManyBytes`,
`MessageTooLarge`, `TooManyInputs`, `InvalidInput` and `Desync`) and gives verdicts (`Warn` or
`Kick`, with a reason the player can read). It knows nothing of the network or the game.

- **`server`** keeps a score for each player. Each report adds its kind's weight times its count,
  set under `[anti_cheat.weights]` (10 for most, 25 for a message too large, 0 for a desync, which
  is as often the engine's or the network's fault). The score falls by `forgive_per_second` (2), so
  an honest player's rare report is forgotten. At `warn_at` (50) the player is warned once, again
  only after the score falls below half of it; at `kick_at` (100) they are disconnected, and their
  reports are ignored until they leave.
- **`null`** is not available, and the runtime then only counts and logs.

The runtime's `AntiCheat` joins them: it takes the reports of the `Network`, and of the
`Replication` or `Rollback` it watches, and the game's own, gives them to the backend, and acts on
its verdicts: `on_warn` and `on_kick` tell the game, and a kick disconnects the peer after them,
so a reason the game sends first arrives before the disconnect. A game lists
`anti_cheat = ["server", "null"]` to use it; without it nothing changes.

Bans, which need an account to hold them, wait for accounts in online services (Phase 16, step 7).

### An authoritative arcade

`arcade_duo`'s host checks every throw: its origin must be the camera's eye (within 0.25 m), its
direction finite, of length 1 and within 60° of where the camera looks, and each seat may throw at
most every 0.25 s, with two throws banked. A refused throw is not played and is reported through
`reject_input`. A kicked guest is told why before it is disconnected, and shows the reason.

`dream_arcade_duo_cheat_check` runs a server and two guests at 75 ms and 5% loss, where the second
guest cheats: it floods the server with junk, runs its steps four times faster, then throws from
elsewhere, too fast, with numbers that aren't numbers, backwards and too often. The check passes
when all five rules are refused, the flood is limited, extra inputs dropped, the cheater kicked and
told why, and the honest guest's crates match the server's and it scores.

ENet's `disconnect` now uses `enet_peer_disconnect_later`, so what was queued for a peer is sent
before the disconnect, as `net_transport` promises; the check found that the reason sent before a
kick was being lost.

### Tests of every message reader

Each reader of messages from the network is given 20,000 broken and hostile messages from a fixed
seed (bits flipped, cut short, bytes put in or added, random bytes): the snapshot backend's host
and guest, the rollback backend, the encrypted transport, during and after the handshake, and the
answers of a Nakama server. None may crash, grow without bound or pass on what wasn't sent. This
found that a broken matchmaker could send a player to an empty address, port 0 or a key that isn't
one; such a match now fails.

## Consequences

- A host is protected from floods, speed hacks and huge messages in every game, with no change to
  the game; the defaults may need raising for a game that sends a lot.
- Each game still decides what an input may do: the engine gives the place to refuse it and to
  report it, and `arcade_duo` shows how.
- Kicking is opt-in, and its weights and thresholds are settings, so a game can tune how strict it
  is. Wrong kicks are the larger risk, so desyncs score nothing by default.
- Cheats that need no changed messages, such as aim bots or seeing through walls, are not detected:
  that needs the server to send only what a player may see, and detection on the player's machine,
  which are later work.
