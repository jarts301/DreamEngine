# 0122. Accounts, bans, friends and lobbies in `online_services`

- Status: Accepted; how Nakama stores it changed in [ADR 0151](0151-a-record-for-each-player.md)
- Date: 2026-12-16

## Context

Online services (ADR 0119) sign a player in with their device and put two waiting players on a free
dedicated server. Players can't choose who they play with, and a server knows a player only by the
connection. Security (ADR 0121) disconnects a cheater, who can reconnect at once: a ban needs an
account to hold it, and the server needs to know which account a connection is.

Phase 16's step 7 adds what players expect from online play: a name, friends and what they are
doing, lobbies that start a match together, and bans. Its second part, a relay for players who
can't reach each other directly, is a later decision.

## Decision

### The interface

`online_services` gains, each with a default that does nothing, so existing backends still build:

- `social()`: whether the backend has the rest.
- **Names**: `set_name`. A player starts as "Player-" and digits; a name is 3 to 16 letters,
  digits, `_` and `-`, unique without regard to case. `SignedIn` now carries the name and the
  session token, and `NameSet` follows a change.
- **Friends and presence**: `add_friend(name)` asks, or accepts an ask; `remove_friend(id)` and
  `block(id)`. `set_activity(Online, InLobby, Playing)` says what the player does, and each few
  seconds `FriendsChanged` gives the list, each friend with a state (`Friend`, `Asked`,
  `AskedYou`, `Blocked`), an activity and their lobby. `FriendAsked` tells of a new ask. A blocked
  player isn't told, can't ask again, and can't invite.
- **Lobbies**: `create_lobby(LobbyDesc)` (a mode, the most players, whether it is listed, and the
  game's own data), `join_lobby` by id or by a 5-letter code, `find_lobbies(mode)`, `invite`
  (friends only), `set_ready`, `set_lobby_data` (the owner's), `send_lobby_message` and
  `leave_lobby`. `LobbyChanged`, `LobbyMessage`, `Invited` and `LobbyLeft` follow. A member not
  heard from in 15 seconds leaves, and the first remaining member owns the lobby.
- **Starting**: `start_lobby()`, the owner's, when at least two members are all ready: matchmaking
  gives the whole lobby one free dedicated server of its mode, and each member gets `MatchFound`,
  as with `find_match`.
- **Verifying a player**: a player sends the server their session token over the encrypted
  connection (ADR 0118); the server calls `verify_player(ticket, token)` and gets `PlayerVerified`
  with the account, `Banned` if the account is banned, or `Failed`, with the ticket it chose. The
  server decides whether an unverified player plays: `arcade_duo`'s let them, so an outage of the
  online services doesn't stop matches.
- **Bans**: `ban(player, reason, minutes)`, for dedicated servers. A banned player can't sign in,
  find a match or use lobbies, and is told for how long and why.

The runtime's `OnlineServices` passes each through, refusing with a reason when the backend has no
social support, and keeps the player's name, token, friends and lobby for the game to show.

### Backends

- **`nakama`** calls RPCs of the engine's module, `tools/online/modules/dream.lua`, over the
  platform's HTTP, which is POST only: no WebSocket. Presence is asked every `presence_seconds`
  (5) and a lobby's state every `poll_seconds` (1), on the worker thread, so the game never waits.
  The module keeps names, friends, presence, lobbies and bans in one storage object, written only
  when unchanged since it was read, as matchmaking's is; that suits a game of a few thousand
  players. Bans live in the module's own state rather than Nakama's account bans, so the rules are
  in one place and a ban is given by a server with the runtime's HTTP key. The matchmaking RPCs
  refuse banned players too. A server verifies a player by calling `dream_hello` with the player's
  own session. Error text from the module reaches players without the Lua file and line.
- **`local`** does all of it inside one program, for checks and for trying a game without a
  server: every instance shares one store.
- **`null`** has none of it.

Every new reply reader in `nakama` is tested with broken and hostile answers, as in ADR 0121.

### Bans from `anti_cheat`

`Verdict` gains `ban_minutes`, and the `server` backend's `[anti_cheat] ban_minutes` (0 by
default, as before) sets it on kicks. The runtime's `AntiCheat` takes `use_bans(OnlineServices&)`
and `set_account(peer, player)`, from `PlayerVerified`; a kick of a peer whose account is known then
bans the account. `arcade_duo`'s dedicated server bans for 10 minutes.

### `arcade_duo`

"With a friend" opens a panel: the player's name, adding friends, the friends list with what each
does, a new lobby, invites, joining by code, the members and who is ready, starting, and chat.
Guests send their session to the server, which verifies them and disconnects a banned one.

- `dream_arcade_duo_lobby_check`: two guests choose names, become friends, one makes a lobby and
  invites the other, both get ready, chat, and start, through `local`. The server verifies both,
  and they play.
- `dream_arcade_duo_cheat_check` now also needs the cheater banned, and refused a match after.
- CI runs both through Nakama in containers.

## Consequences

- A game gets names, friends, lobbies and bans with the same interface whatever the backend, and
  one that lists no online services pays nothing.
- Polling over HTTP is simple and works on every platform, at the cost of a second's delay in a
  lobby and a few seconds in presence. A WebSocket backend can come later behind the same calls.
- One storage object limits the number of players; a bigger game needs per-player objects or
  Nakama's own friends and groups, which a later backend can use.
- Accounts from stores (Google Play, Apple, Steam) and linking devices are later work; an account
  is still a device's until then.
