# Online services

Online services sign players in and put them in matches: a player picks "Play online", and
matchmaking puts them and another player on a free dedicated server
([Dedicated servers](dedicated-servers.md)), giving both its address and its key. The engine's
backend is Nakama, a game server you run yourself (Apache 2.0), with the engine's matchmaking as a
module for it. This guide covers using it in a game, running Nakama, and hosting it. The design is
in ADR [0119](../adr/0119-online-services.md).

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
| `nakama` | Nakama over its HTTP API, on a thread of its own. Signs in with an id it makes for the device and keeps in a user file, and asks matchmaking again each second while a player waits. |
| `local` | Within one program, for tests: matchmaking hands out the server offered in the same program, or `[online_services.local]`'s `address`, `port` and `server_key`. |
| `null` | No services: every request fails. |

## Signing in

`sign_in()` signs the player in with this device's id, making an account the first time.
`find_match` signs in first if needed, so a game rarely calls it alone. The id is kept in the user
file `online_device.txt`: deleting it makes the player a new one. A program that plays more than
one player, as a check does, gives each its own file: `initialize(app, "online_device_2.txt")`.

`SignedIn` carries the player's id, Nakama's user id.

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
| `docker-compose.yml` | Postgres, Nakama with the module, and two of `arcade_duo`'s servers |
| `modules/dream.lua` | The engine's matchmaking, which Nakama loads when it starts |

Build the server image first ([Dedicated servers](dedicated-servers.md#in-a-container)), then from
the engine's folder:

```sh
PUBLIC_ADDRESS=192.168.1.20 docker compose -f tools/online/docker-compose.yml up -d
docker compose -f tools/online/docker-compose.yml logs -f server-1
docker compose -f tools/online/docker-compose.yml down        # -v also deletes the database
```

`PUBLIC_ADDRESS` is this machine's address on the network. Nakama listens on port 7350 and the
servers on UDP 27015 and 27016. Nakama's console, on port 7351, is not published: add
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
the computer's firewall.

## Hosting

On a Linux machine with Docker, as for a dedicated server:

1. Set your own secrets, in an `.env` file beside the compose file, never in the repository:

   ```sh
   DATABASE_PASSWORD=...
   NAKAMA_SERVER_KEY=...     # the game's server_key
   NAKAMA_HTTP_KEY=...       # the servers' http_key
   PUBLIC_ADDRESS=203.0.113.5
   ```

2. Put HTTPS in front of port 7350: a reverse proxy such as Caddy or nginx with a certificate, and
   give games `url = "https://nakama.example.com"`. Release builds on phones and Apple's platforms
   refuse plain HTTP.
3. Open the proxy's port 443 and the servers' UDP ports. Keep Postgres and Nakama's 7350 and 7351
   closed to the internet.
4. Run more servers, on this machine or others, each with its own `duo.server_id`, port and
   `PUBLIC_ADDRESS`, pointing at the same Nakama.

The server key in the game isn't a secret: anyone with the game has it. The HTTP key is, as is the
database's password.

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

## What is not here yet

- Lobbies, parties and friends: Nakama has them, over its WebSocket, which the engine doesn't
  have yet.
- Players hosting over the internet: a relay for players behind NAT.
- Store accounts (Steam, Epic, Google Play, Game Center), as game modules of this interface.
