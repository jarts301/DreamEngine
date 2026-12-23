# 0150. Data kept online for each player

- Status: Accepted
- Date: 2026-12-23

## Context

The online services keep names, friends, lobbies, ratings and match history
([ADR 0119](0119-online-services.md), [0122](0122-accounts-friends-lobbies.md),
[0131](0131-ranked-play.md)), all of the engine's own. A game had nowhere to keep what is its own for
each player: a chosen deck, coins, unlocked cards. `cloud_saves` ([ADR 0095](0095-cloud-saves-and-presence.md))
keeps a player's saves in a store's cloud, which a dedicated server can neither read nor trust.

## Decision

`online_services` gains **named entries of text for each player**, up to 16 KB each, of two kinds:

| Kind | Changed by | Read by | For |
|---|---|---|---|
| `Player` | The player's game | The player and the game's servers | Options, a chosen deck |
| `Server` | Dedicated servers, with Nakama's HTTP key | The player and the game's servers | Coins, unlocked cards |

- **Two kinds, not permissions for each entry.** Who may change an entry is part of asking for it, so
  a game can't leave coins open by mistake.
- **Every save says which copy it changes**, by the version it was loaded or saved with. If that isn't
  the copy there now, nothing is saved, and `DataConflict` brings the current one. Two devices, or two
  servers that each add a coin, never undo each other's change.
- **Versions are the module's own**, new at each write. Nakama's are made from the value, so an entry
  that changed and changed back would look untouched.
- **Up to 8 entries are saved together, all or none**, also of several players, so both players of a
  match get their reward or neither does.
- **At most 32 entries of each kind for a player**, and 64 KB in one save, so a player can't fill the
  database.
- **Text, not objects**, so the engine doesn't choose a format for the game. It must be UTF-8 without
  zero characters, which Postgres doesn't keep.

In Nakama, the entries are storage objects owned by the player, which go with the account when it is
deleted, and which only the engine's module reads or writes. A player's program can call Nakama's
storage directly and make objects of its own in any collection, so **the module refuses direct writes
and deletions in collections starting with `dream_`**. A game's own collections stay as they were.

It is part of the `online_services` interface rather than one of its own, as it needs the same player,
session and server key. `null`, and modules that don't have it, answer Failed.

## Consequences

- The player is the device's id ([ADR 0119](0119-online-services.md)). Someone who reinstalls the game
  or changes phones is a new player, without the old one's data, until players can sign in with a
  store's account. A game should have that before it sells anything it keeps here.
- Only a dedicated server gives `Server` data. A match hosted by a player, or through the relay, can't.
- A host with the HTTP key can change any player's `Server` data: it stays on servers alone, as for
  bans and results.
- `local` keeps the data while the program runs.
- Two saves at the very same moment can put a player's count of entries a little over 32.

## Not done

- Data that the player may not see, and data that every player reads.
- Watching for changes: a player's game loads again when it expects one, as after a match.

## What was checked

- Tests of both modules and the runtime: conflicts, saves of all or none, limits, and broken answers.
- `arcade_duo`'s ranked check: its server gives each player coins after both matches, and the player's
  chosen leaderboard is kept.
- The module in a running Nakama 3.43, with `tools/online/test_module.py`: what a player's program can
  try through the module's calls and Nakama's own, and eight servers that each add ten coins at once.
- `arcade_duo`'s ranked matches between a server and two players through that Nakama, on Windows.
