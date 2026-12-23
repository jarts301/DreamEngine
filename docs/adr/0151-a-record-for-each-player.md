# 0151. A record for each player in the Nakama module

- Status: Accepted
- Date: 2026-12-23

## Context

The Nakama module kept every player's name, friends, ban and presence, and every lobby, in one storage
object ([ADR 0122](0122-accounts-friends-lobbies.md)), and every server, search and ranked match in
another ([ADR 0119](0119-online-services.md)). Each call read its whole object and wrote it back if
nobody else had, or tried again.

Every player online says what they are doing each 5 seconds, so they all wrote the same object. With
Nakama and its database on two cores of a Ryzen 9 9950X, 100 players online were served in 22 ms. With
200, calls spent their time trying again: 40% were turned away as "busy", and the others took 5
seconds. The object also kept everyone who ever signed in, so it only got slower.

## Decision

**Each player, lobby, server and search is an object of its own.** Calls about different ones never
wait for each other.

| Collection | One for each | Holds |
|---|---|---|
| `dream_players` | Player, theirs | Name, friends, invites, ban |
| `dream_presence` | Player, theirs | What they are doing, and their lobby |
| `dream_names` | Name, in small letters | Whose it is |
| `dream_lobbies`, `dream_lobby_codes` | Lobby; code | The lobby; its id |
| `dream_servers` | Server | Where it is, its players, who it is held for |
| `dream_searches` | Player looking for a match, theirs | Mode, rating, and the match found |
| `dream_matches` | Server | Its last five ranked matches |
| `dream_pairings` | Mode | When its players were last paired |

- **A call changes several objects together or none.** It reads the ones it needs, and writes those it
  changed in one transaction, each only if nobody wrote it since. Otherwise it starts again. Two
  players asking for one name, or the last place in a lobby, can't both have it.
- **Each match is written alone**: a server, two searches and, if ranked, the match. While players wait,
  a mode is paired at most twice a second, by whichever call comes first, and only if a server is free.
- **That a player still waits, or is in a lobby, is written every 3 seconds**, not at each call.
- **What is a player's goes with their account** when it is deleted, and their name is free again.
- **Lobbies left without a word** are closed by the next lobbies made, from the oldest.
- The calls and their answers are the same, so games and servers need no change.

**The first start carries the old objects over**: names, friends, bans and ranked matches being played.
It removes them once everything is written, and goes on where it was if it is stopped. Lobbies, searches
and invites aren't kept: they last only while someone plays.

## Consequences

- With the same two cores and 100 servers, 2,000 players online were served in 4 ms, none turned away.
  1,000 took about half a core. A rented machine's cores are slower.
- 200 players who searched within two seconds were paired on 100 servers in about a second, two on each.
- **There is no way back but a backup**: the module before this one can't read these objects.
- A player whose match was found has 30 seconds to ask for it, as long as the server is held.
- `dream_ban` refuses an id that isn't an account's.
- A mode's ratings are still one object ([ADR 0131](0131-ranked-play.md)), written once a match. With
  5,000 rated players, reporting a result took 74 ms and the leaderboard 52 ms; with 20,000, 199 and 260.
- Searches for lobbies, and matchmaking, look at up to 1,000 lobbies, servers and players at once.

## What was checked

With Nakama 3.43 in Docker:

- `tools/online/test_module.py`, with new tests of many players at once: signing in, saying what they
  do, wanting one name, one lobby or a match, and asking each other to be friends.
- The carrying over, from data made by the module before: 129 players, and one with a deleted account.
- `arcade_duo`'s lobby and ranked matches, with its servers and players on Linux.
