# Online services

Online services sign players in and put them in matches: a player picks "Play online", and
matchmaking puts them and another player on a free dedicated server
([Dedicated servers](dedicated-servers.md)), giving both its address and its key. The engine's
backend is Nakama, a game server you run yourself (Apache 2.0), with the engine's matchmaking as a
module for it. Players also have names, friends and lobbies to play with them, and servers can
check who a player is and ban cheaters. Ranked modes pair players by skill rating, from results
their dedicated server reports, with history and leaderboards. This guide covers using it in a game,
running Nakama, and hosting it. The design is in ADRs [0119](../adr/0119-online-services.md),
[0122](../adr/0122-accounts-friends-lobbies.md), [0131](../adr/0131-ranked-play.md) and
[0133](../adr/0133-realtime-socket.md).

## In short

```toml
# dream.toml
[online_services.nakama]
url = "https://nakama.example.com"     # Nakama's API, on port 7350 unless a proxy is in front
server_key = "my-server-key"           # Nakama's socket.server_key

[modules.windows]
online_services = ["nakama", "null"]   # and on each platform the game is online on

# The dedicated server offers itself to matchmaking with Nakama's HTTP key, given on its command
# line rather than built into it.
[modules.server]
online_services = ["nakama", "null"]
```

```cpp
#include "dream/runtime/online_services.h"

runtime::OnlineServices m_online;

// In on_start:
if (auto ready = m_online.initialize(app); !ready.has_value()) { return ready; }

// "Play online":
m_online.find_match("duo");

// Each frame:
m_online.update();
for (const online_services::Event& event : m_online.events()) {
    switch (event.kind) {
    case online_services::EventKind::MatchFound:
        // Refuse any server but the one matchmaking gave, then join it.
        (void)m_network.set_server_key(event.match.server_key);
        (void)m_network.connect({.address = event.match.address, .port = event.match.port});
        break;
    case online_services::EventKind::Failed:
        show_message(event.message);    // Written for players: "No match was found in 120 seconds"
        break;
    default:
        break;
    }
}
```

Without a `url`, or with no `online_services` module, the game has no online services:
`available()` is false and every request fails, so hide "Play online". `samples/arcade_duo` does
all of this.

## Backends

| Backend | What it does |
|---|---|
| `nakama` | Nakama over its HTTP API, on a thread of its own. Signs in with an id it makes for the device and keeps in a user file, and asks matchmaking again each second while a player waits. Keeps Nakama's realtime socket open where the platform can, so lobbies and friends change as they happen ([below](#changes-as-they-happen)); without it, asks what friends do each `presence_seconds` (5) and a lobby's state each `poll_seconds` (1). |
| `local` | Within one program, for tests: matchmaking hands out the server offered in the same program, or `[online_services.local]`'s `address`, `port` and `server_key`. Names, friends, lobbies, bans and players' data are shared by every player in the program, and last as long as it runs. |
| `null` | No services: every request fails. |

## Signing in

`sign_in()` signs the player in with this device's id, making an account the first time.
`find_match` signs in first if needed, so a game rarely calls it alone. The id is kept in the user
file `online_device.txt`: deleting it makes the player a new one. A program that plays more than
one player, as a check does, gives each its own file: `initialize(app, "online_device_2.txt")`.
When the file is there and can't be read, such as while another program holds it, `initialize` fails
rather than make the player a new one; the game can try again.

`SignedIn` carries the player's id (Nakama's user id), their name, and the session token. A banned
player's sign-in fails, saying for how long and why.

The id is lost with the app's data, and the player with it, unless they keep them as below.

## Getting a player back on another device

People play at once, with no account. To find the same player after reinstalling, or on a new phone,
they make a **recovery code** or link a **store account**, both optional
([ADR 0152](../adr/0152-player-accounts.md)). Show these only when `m_online.accounts()` is true:

```cpp
m_online.request_accounts();          // AccountsFound: event.accounts.recoverable(), what is linked
m_online.request_recovery_code();     // RecoveryCode: event.text, to show once
m_online.sign_in_with_code(typed);    // SignedIn as that player, or NoSuchPlayer
m_online.delete_player();             // PlayerDeleted: ask twice first
```

Capitals, spaces and dashes in a typed code don't matter. A new code cancels the one before.

A store account comes from a `player_account` module, which asks the store for a proof. A proof usually
works once, so ask for one each time:

```cpp
m_account.request_proof(player_account::Ask::Player);
// ...once m_account.update() brings Proved:
m_online.link_account(event.proof);   // AccountLinked, or AccountInUse
m_online.sign_in_with(event.proof);   // SignedIn as the account's player, or NoSuchPlayer
```

| Module | What it does |
|---|---|
| `local` | A made-up account, `[player_account.local] name`, for tests. Nakama takes it only from a game with `[online_services.nakama] test_accounts = true`. **Never release a game with it**: anyone can make up the same name |
| `null` | No account |
| Your game's | A real store's, such as Google Play Games ([Game modules](../adr/0093-game-module-folders.md)). Its `Proof` says `google`, `apple`, `steam` or `game_center`; `player_account.h` lists what each needs |

What the game must do:

- **Ask when an account already has another player** (`AccountInUse`): play as them, or stay. Players are
  never merged.
- **Warn before changing player** when this one has no code or account, since they would be lost.
- **Tell the player to keep the code secret.** Whoever has it has the player. A new code stops the old
  one, but not a device that already used it.
- **Say what deleting removes**: name, friends, ranking and data, at once and for good.

Put the new `dream.lua` on Nakama before a game that uses this. For store accounts, Nakama also needs
the game's credentials with the store ([Hosting](hosting.md#store-accounts)).

In `arcade_duo`, "Standings" leads to a screen that does all of this.

## Matchmaking

`find_match(mode)` puts the player in the queue for `mode`, a name of the game's own for a kind of
match. When two players of a mode are waiting and a server of that mode is free, both get
`MatchFound` with its address, port and key. A search gives up after `match_timeout_seconds` (120
by default) with `Failed`; `cancel_match()` stops it with `Cancelled`.

The key is the server's identity (ADR [0118](../adr/0118-encrypted-transport.md)): give it to
`Network::set_server_key` before connecting, and the connection fails if anyone but that server
answers. The game must list a `net_crypto` module for that.

## Servers offering themselves

A dedicated server calls `offer_server` once it hosts, and `set_server_players` whenever a player
joins or leaves:

```cpp
m_online.offer_server({.id = "eu-1", .address = public_address, .port = m_network.port(),
                       .server_key = m_network.key(), .mode = "duo"});
```

It tells matchmaking every five seconds, and at once when its players change. Matchmaking hands
out only a server it heard from in the last 15 seconds that has no players, and holds it for 30
seconds for the two players it gave it to. A server that stops forgets nothing: it is just no
longer handed out.

The address is where players reach the server, not where it listens: in a container, the host
machine's public address. `arcade_duo` takes it from `duo.public_address`.

Offering a server needs Nakama's HTTP key, `online_services.nakama.http_key`. Players never have
it, so they can't offer servers. Give it to the server on its command line or in `DREAM_SETTINGS`,
not in `dream.toml`, which ships with the game.

## Running Nakama

`tools/online/` has everything, for Docker Compose:

| File | What it is |
|---|---|
| `docker-compose.yml` | Postgres, Nakama with the module, two of `arcade_duo`'s servers, and the relay |
| `modules/dream.lua` | The engine's matchmaking, which Nakama loads when it starts |

Build the server image first ([Dedicated servers](dedicated-servers.md#in-a-container)), and the
relay's ([below](#the-relay)), then from the engine's folder:

```sh
PUBLIC_ADDRESS=192.168.1.20 docker compose -f tools/online/docker-compose.yml up -d
docker compose -f tools/online/docker-compose.yml logs -f server-1
docker compose -f tools/online/docker-compose.yml down        # -v also deletes the database
```

`PUBLIC_ADDRESS` is this machine's address on the network. Nakama listens on port 7350, the
servers on UDP 27015 and 27016, the ranked server on UDP 27017, and the relay on UDP 27100. Nakama's console, on port 7351, is not published: add
`"7351:7351"` to its ports to look at accounts and the matchmaking state (storage collection
`dream_matchmaking`), and give it a password with `--console.password`.

On Windows PowerShell, set the address first: `$env:PUBLIC_ADDRESS = "192.168.1.20"`.

Docker Desktop doesn't carry a container's UDP traffic back in through the computer's own address,
so players in containers on the same computer, as in a test, can't reach the servers at
`PUBLIC_ADDRESS`. Give those tests `PUBLIC_ADDRESS=host.docker.internal`, which containers reach;
on Linux, run the players with `--network host` and `PUBLIC_ADDRESS=127.0.0.1`, as CI does.

### From a phone during development

A phone reaches Nakama at the computer's address, as `url = "http://192.168.1.20:7350"`, not
`127.0.0.1`, which is the phone itself. Debug Android builds allow plain HTTP for this; release
builds, and iOS and macOS always, need HTTPS. Allow port 7350 (TCP) and the servers' UDP ports in
the computer's firewall, and the relay's, UDP 27100, with `[network.relay] address` the computer's
address too.

## Hosting

For real players, follow [Hosting the online services](hosting.md), which runs
`tools/online/production`: Nakama behind HTTPS, secrets in files of their own, backups, health
checks and alerts, and relays and servers in several regions (ADR
[0130](../adr/0130-running-the-services.md)). In short, on a Linux machine with Docker, with the
development compose file:

1. Set your own secrets, in an `.env` file beside the compose file, never in the repository:

   ```sh
   DATABASE_PASSWORD=...
   NAKAMA_SERVER_KEY=...     # the game's server_key
   NAKAMA_HTTP_KEY=...       # the servers' http_key
   RELAY_SECRET=...          # shared by Nakama and the relay, which checks players' tickets
   PUBLIC_ADDRESS=203.0.113.5
   ```

2. Put HTTPS in front of port 7350: a reverse proxy such as Caddy or nginx with a certificate, and
   give games `url = "https://nakama.example.com"`. Release builds on phones and Apple's platforms
   refuse plain HTTP.
3. Open the proxy's port 443 and the servers' UDP ports. Keep Postgres and Nakama's 7350 and 7351
   closed to the internet.
4. Run more servers, on this machine or others, each with its own `duo.server_id`, port and
   `PUBLIC_ADDRESS`, pointing at the same Nakama.

The server key in the game isn't a secret: anyone with the game has it. The HTTP key is, as are
the relay's secret and the database's password.

## Your own matchmaking

`modules/dream.lua` is short, and yours to change: skill or region in the queue, more players a
match, parties. A game asks for what it wants through the mode's name, such as `"duo-eu"`. Keep
the four RPCs' names and answers, which the `nakama` backend calls:

| RPC | Called by | Answers |
|---|---|---|
| `dream_find_match` `{"mode"}` | a player, once | `{"status": "waiting"}` or a match |
| `dream_match_status` `{"mode"}` | a player, each second | the same |
| `dream_cancel_match` | a player | `{}` |
| `dream_server_heartbeat` `{"id", "address", "port", "key", "mode", "players"}` | a server, with the HTTP key | `{"ok": true}` |

A match is `{"status": "found", "address", "port", "key"}`.

The social RPCs, `dream_hello`, `dream_set_name`, `dream_presence`, `dream_add_friend`,
`dream_remove_friend`, `dream_block`, `dream_lobby_*` and `dream_ban`, are listed at the top of the
module with what they take and give. Errors the module raises reach players as they are written,
so write them for players.

## Names

A player is "Player-" and four digits until they choose a name with `set_name`: 3 to 16 letters,
digits, `_` and `-`, which no one else has, whatever the case. `NameSet` follows, or `Failed` with
the reason. `OnlineServices::name()` is the current one.

## Friends

```cpp
m_online.add_friend("Ana");             // Asks Ana, or accepts if Ana asked first.
m_online.set_activity(online_services::Activity::Online);   // Online, InLobby or Playing.

case online_services::EventKind::FriendAsked:      // event.from asked: add them to accept.
case online_services::EventKind::FriendsChanged:   // event.friends: the whole list.
```

Each `Friend` has a `player` (id and name), a `state` (`Friend`, `Asked`, `AskedYou`, `Blocked`), an
`activity`, and while in a lobby its id. A friend is `Offline` once they stop saying what they do,
after 15 seconds. `remove_friend(id)` and `block(id)` take the friend's id; a blocked player
isn't told, can't ask again and can't invite. Call `set_activity` when the player's activity
changes: the backend repeats it every few seconds.

## Lobbies

A lobby gathers players before a match, as a party of friends or anyone with its code:

```cpp
m_online.create_lobby({.mode = "duo", .max_players = 2, .listed = false});
m_online.invite(friend_id);             // A friend gets Invited, with the lobby's code.
m_online.join_lobby("K7QX2");           // By code or id.
m_online.set_ready(true);
m_online.send_lobby_message("ready?");
m_online.start_lobby();                 // The owner, once everyone is ready.

case online_services::EventKind::LobbyChanged:   // event.lobby: members, who is ready, the owner.
case online_services::EventKind::LobbyMessage:   // event.from said event.text.
case online_services::EventKind::MatchFound:     // Every member: the server to join, as before.
case online_services::EventKind::LobbyLeft:      // Left, or the lobby closed.
```

A listed lobby is found by `find_lobbies(mode)`, which gives `LobbiesFound`. The owner can keep the
game's own data in the lobby with `set_lobby_data`, such as a map. A member not heard from in 15
seconds leaves, and the next member owns the lobby. Starting needs at least two members, all ready,
and a free server of the lobby's mode, which is then the whole lobby's.

## Changes as they happen

A signed-in player keeps Nakama's realtime socket open, a WebSocket on the API's port (ADR
[0133](../adr/0133-realtime-socket.md)). The engine's module sends each lobby member the lobby as it
changes, and tells a player when their friends change or someone asks or invites them, so
`LobbyChanged`, `LobbyMessage`, the lobby's `MatchFound`, `FriendAsked`, `FriendsChanged` and
`Invited` arrive within a round trip rather than at the next poll. Every request is still sent over
HTTP. `realtime()` says whether the socket is open now.

```toml
[online_services.nakama]
realtime = true                 # The default; false only polls, as before.
realtime_poll_seconds = 5       # How often a lobby is still asked for while the socket is open.
```

While it is closed (a platform without WebSockets, a proxy that refuses them, or a network that
dropped), the backend polls as before and opens it again, after a second, then waiting longer up to
30 seconds. A proxy in front of Nakama must pass WebSockets on to `/ws`: Caddy, as in
`tools/online/production`, does without more settings. The `sdl3` and `headless` platforms open
WebSockets on Windows, Linux, Macs, iPhones and Android with the systems' own clients.

## The relay

Players can host for each other over the internet through a relay, `dream_relay`
([Networking](networking.md#through-a-relay), ADR [0123](../adr/0123-relay.md)). It lets in only
players with a **ticket** from online services, good for two minutes, so it needs no account of its
own and a banned player can't use it:

```cpp
m_online.request_relay_ticket();

case online_services::EventKind::RelayTicket:
    m_network.set_relay_ticket(event.token);
    m_network.host({.address = "relay"});        // Or connect to "relay:<code>".
    break;
```

Nakama's module signs tickets with the secret in its `DREAM_RELAY_SECRET`, which the compose file
sets from `RELAY_SECRET`, and the relay checks them with the same secret, `[relay] secret`; the
`local` backend signs them with `[online_services.local] relay_secret`. A game whose services have
no secret can't use a relay.

A lobby can start on the relay instead of a server: its owner hosts a room and calls
`start_lobby_on_relay(room, m_network.key())`, and every member gets `MatchFound` with
`match.relay`, the room, and the owner's key in `match.server_key`. The others set the key and
connect to `"relay:" + match.relay`. `arcade_duo` does this when `start_lobby` fails because no
server is free.

The relay is a server program of the engine's own, built as games' servers are:

```sh
docker build -f tools/server/Dockerfile --build-context engine=. \
    --build-arg TARGET=dream_relay_server --build-arg PORT=27100 -t dream-relay .
docker compose -f tools/online/docker-compose.yml up -d nakama relay
```

Its settings are in `tools/relay/dream.toml`: its port, how many players, rooms and guests in a
room it takes, `[network.limits]` on what each player sends it, `[network.connections]` on players
still connecting, `code_prefix`, and `host_grace_seconds`, how long a room waits for a host that
dropped to take it back by its key (ADR [0128](../adr/0128-reconnecting.md)). Its `[network.reconnect] enabled` stays `false`: players'
sessions run through it, from player to player. Open its UDP port to the
internet. It logs its rooms, players and messages each minute.

It also tells a host and its guest where it sees each other, so they can connect directly and
leave it out of the match ([Networking](networking.md#playing-directly), ADR
[0134](../adr/0134-direct-connections.md)). Update relays before games: a relay takes games of the
version before, which play through it, but a game refuses a relay older than itself.

### Relays in several regions

A game with players far apart runs a relay near each group of them (ADR
[0130](../adr/0130-running-the-services.md)). Each relay's room codes start with its own
`[relay] code_prefix`, so a room's code says which relay it is on. The services list the relays,
and a ticket says which to use:

```cpp
m_online.request_relay_ticket("europe");          // To host: the relay in a region.
m_online.request_relay_ticket({}, code);          // To join: the relay with that room.

case online_services::EventKind::RelayTicket:
    if (!event.match.address.empty()) {           // Empty: the game's own [network.relay].
        m_network.use_relay(event.match.address, event.match.port);
    }
    m_network.set_relay_ticket(event.token);
```

A region without a relay gets the first. Nakama's module reads its relays from `DREAM_RELAYS`,
which the compose files fill from `RELAYS`:

```sh
RELAYS=europe E relay-eu.example.com:27100; americas A relay-us.example.com:27100
```

The `local` backend reads them from `[online_services.local.relays.<region>]`, with `prefix`,
`address` and `port`. `arcade_duo` hosts in `duo.relay_region`.

## Who a player is, and bans

A dedicated server knows players only by their connection. To know their account, each player
sends the server `OnlineServices::token()` once connected, over the encrypted connection, and the
server asks:

```cpp
m_server_online.verify_player(peer, token);   // The ticket is the server's own, such as the peer.

case online_services::EventKind::PlayerVerified:  // event.ticket is event.from.
    m_anti_cheat.set_account(event.ticket, event.from.id);
    break;
case online_services::EventKind::Banned:          // event.ticket is banned: event.message says why.
    disconnect(event.ticket);
    break;
```

`Failed` means the token is no one's or the services can't be reached: the server decides whether
such a player plays. A server bans with `ban(player, reason, minutes)`, which needs the HTTP key;
`anti_cheat` does it for a kicked player when `[anti_cheat] ban_minutes` is above 0 and
`m_anti_cheat.use_bans(m_server_online)` was called ([Security](security.md)). A banned player
can't sign in, find a match or use lobbies until the ban ends, and is told why.

`samples/arcade_duo` does all of this: "With a friend" opens its friends and lobby panel, and its
server verifies every player and bans cheaters for 10 minutes.

## Game versions

Online services send each mode as `<mode>@<version>`, the version being `[network] version` or the
game's own (ADR [0129](../adr/0129-game-versions.md)). So matchmaking pairs only players of one
version, servers are offered to players of theirs, and a list of lobbies shows only theirs. The game
sees modes as it named them. A lobby of another version joined by its code is left at once, and
the game hears `Failed`: "That lobby plays version 1.3 and this game is version 1.4".

The services can also turn away versions too old to play at all. Signing in, such a game hears
`UpdateRequired`, with the oldest version taken in `event.text`, and doesn't sign in:

```cpp
case online_services::EventKind::UpdateRequired:
    show(std::format("Version {} or newer is needed: update the game", event.text));
    break;
```

`update_required()` keeps it for the menu. The local services take
`[online_services.local] oldest_version = "1.4"`. Nakama takes the runtime setting
`DREAM_OLDEST_VERSION`, which `docker-compose.yml` fills from `OLDEST_VERSION`:

```sh
OLDEST_VERSION=1.4 docker compose -f tools/online/docker-compose.yml up -d
```

A game that gives no version, and a server checking a player, are never told. A Nakama module of
your own that reads modes gets them with `@<version>`.

## Ranked play

Ranked modes pair players by skill rating, and their dedicated server reports who won
(ADR [0131](../adr/0131-ranked-play.md)). Which modes are ranked is the services' setting, so a
player's game can't choose: Nakama's `DREAM_RANKED_MODES`, which `docker-compose.yml` fills from
`RANKED_MODES`, or the local services' `ranked_modes`:

```sh
RANKED_MODES="duo_ranked" docker compose -f tools/online/docker-compose.yml up -d
```

```toml
[online_services.local]
ranked_modes = ["duo_ranked"]
rating_gap = 100              # How far apart two players' ratings may be at first,
rating_gap_per_second = 25    # and how much more for each second they wait.
```

Nakama takes the gap as `RATING_GAP="100 25"`. A ranked `find_match` waits for another player of a
close rating, and gives `MatchFound` as for any mode, only ever on a dedicated server. Ratings are
Glicko-2: a new player is 1500 and unsure, so their first matches move them far
(`online_services/ratings.h`).

The server, which knows each player's account from `verify_player`, reports the result when the
match ends: each player's score, a higher one winning. The services take it only for the match
they made on that server for exactly those players, and only once:

```cpp
const std::vector<online_services::Score> scores{{.player = first_account, .score = 10},
                                                 {.player = second_account, .score = 7}};
m_server_online.report_result(scores);

case online_services::EventKind::ResultRecorded:
    // event.results: each player's score, and rating before and after. Tell the players.
    for (const online_services::PlayerResult& result : event.results) {
        send_rating(result.player.id, result.before.value, result.after.value);
    }
    break;
```

For a rematch, the server asks once both players want one: `request_rematch(players)` gives
`RematchReady`, and the next match on the same server counts too, reported in the same way.
Players read their own last matches and a mode's leaderboard:

```cpp
m_online.request_match_history(10);     // MatchHistory: event.history, the newest first.
m_online.request_leaderboard("duo_ranked", online_services::LeaderboardRange::Top, 10);
m_online.request_leaderboard("duo_ranked", online_services::LeaderboardRange::AroundMe, 5);
// LeaderboardFound: event.leaderboard, each with its rank, player and rating. Around a player
// who hasn't played a ranked match yet is empty.
```

Leaderboards and ratings are by the mode as the game names it, the same for every version. The
store leaderboards of Game Center and Google Play are a different module, `leaderboards`, for the
scores a game submits itself.

### In arcade_duo

`samples/arcade_duo` has a ranked mode, `duo_ranked` (ADR [0132](../adr/0132-arcade-duo-ranked.md)),
which `docker-compose.yml` ranks by default and plays on a server of its own, `server-ranked`,
started with `duo.mode=duo_ranked`. "Play ranked" in the lobby finds a match. The match lasts
`duo.match_seconds`, 90 by default, or until every crate is down; the server then reports both
scores, and each player sees who won and both ratings before and after, with Rematch and Leave. A
rematch starts on the same server once both players ask. A player who leaves a running match loses
it. "Standings" shows the player's last ten ranked matches and the leaderboard, at the top or around
them. The check `dream_arcade_duo_ranked_check` plays two ranked matches with the local services,
and CI plays them through Nakama.

## Data for each player

A game can keep up to 32 entries of each kind for each player, each a key and up to 16 KB of text,
usually JSON (ADR [0150](../adr/0150-player-data.md)):

| Kind | Who changes it | For |
|---|---|---|
| `DataKind::Player` | The player's game, so a cheater too | Options, a chosen deck |
| `DataKind::Server` | Only a dedicated server | Coins, unlocked cards, rewards |

The player and the game's servers can read both. A player loads their data and saves their own:

```cpp
m_online.load_data(k_my_data);           // Every entry, or only the keys given after it.

// Later, among events():
case online_services::EventKind::DataLoaded:
    for (const online_services::DataEntry& entry : event.data) {
        if (entry.key == "deck") { m_deck = entry; }
    }
    break;

// When the player chooses another deck:
m_deck.key = "deck";
m_deck.value = "[4, 8, 15]";
m_online.save_data(k_my_data, std::span(&m_deck, 1));
```

The number is the game's own, and comes back as `event.ticket`, to tell answers apart.

**A save changes the copy it was loaded from.** `entry.version` says which that is, and is empty for
an entry that isn't there yet. The answer is one of these:

- `DataSaved`: `event.data` has the entries with their new versions. Keep them for the next save.
- `DataConflict`: another device or server changed an entry first, and nothing was saved. `event.data`
  has the copies there are now. Work the change out again from those, and save again.
- `Failed`: nothing was saved, or the answer was lost on its way. Load again before trying again.

Wait for the answer before saving the same entry again. An empty value removes an entry.

A dedicated server, which has Nakama's HTTP key, loads any player's data and saves the second kind.
Up to 8 entries are saved together, all or none:

```cpp
m_online.load_player_data(k_reward, winner.id, coins_key);
// ...then, from what DataLoaded gave for both players:
m_online.save_player_data(k_reward, std::vector{winner_coins, loser_coins});
```

Three things to know:

- **Never keep anything of value in a player's own entries.** A server that uses them, such as a deck,
  checks them first: that the player has those cards.
- **A player who reinstalls the game or changes phones is a new player**, unless they made a recovery
  code or linked an account ([above](#getting-a-player-back-on-another-device)).
- **Put the new `dream.lua` on Nakama before a game that uses this.** It also refuses direct writes to
  the engine's collections, whose names start with `dream_`, through Nakama's own storage calls.

In `arcade_duo`, the server gives coins after each ranked match, and "Standings" shows them and
remembers which leaderboard the player last looked at.

## What is not here yet

- Matchmaking still asks each second while a player waits; only lobbies and friends come over the
  realtime socket.
- A mode's ratings live in one storage object, for a game of several thousand ranked players.
- Modules for real store accounts (Google Play Games, Game Center, Steam): each game adds its own.
- Ranked matches hosted by a player, on a local network or through the relay: only a dedicated
  server's result is trusted.
- Seasons, ratings that fall when a player stops playing, and ranked matches of teams.
