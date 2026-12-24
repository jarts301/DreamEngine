# 0119. Online services: `online_services` with Nakama, and matchmaking onto dedicated servers

- Status: Accepted; how Nakama stores it changed in [ADR 0151](0151-a-record-for-each-player.md)
- Date: 2026-12-15

## Context

Online play's first steps (ADRs 0114, 0115, 0117 and 0118) let players on one network find a host,
keep their worlds in sync, play on a dedicated server, and encrypt every message. Over the
internet, players still have to type a server's address, and nothing says which server is free.
Step 4 of Phase 16 is online services: a player signs in, asks for a match, and is put on a free
server with its address and the key that proves it is that server.

The plan named Nakama (Apache 2.0), a game server that studios run themselves, with accounts,
storage and server code of its own. Store services (Steam, Epic, Google Play, Game Center) come
later as game modules, under the same interface.

Nakama's own clients use a WebSocket for real-time features. The engine has none, but every
platform module already sends HTTP requests (`Platform::post_http`, used by crash reports and
analytics), and Nakama answers the same calls over HTTP.

## Decision

### An interface for online services

A new interface, `online_services`, is what a game asks of the services, in a game's words: sign
in; find a match of a mode (`"duo"`), and cancel it; and for a dedicated server, offer itself to
matchmaking and say how many players it has. Results come back as events at `poll`: `SignedIn`
(with the player's id), `MatchFound` (with the server's address, port and key), `Failed` (with a
message a player can read) and `Cancelled`. The service is given the user files, where it keeps
this device's id, and a way to send HTTP requests, so a backend needs no platform code.

Backends:

- `nakama`, through Nakama's HTTP API, on a thread of its own so a game never waits on the network.
  It signs in with a device id it makes once and keeps in a user file, renews the session when it
  ends, and asks matchmaking again each second while it waits. Settings: `[online_services.nakama]`
  `url`, `server_key` (Nakama's, which clients send) and, for a server only, `http_key`. It reads
  JSON with yyjson.
- `local`, within one program, for tests and a game's checks: matchmaking hands out the server
  offered in the same program, or the one in the settings.
- `null`, which answers every request with `Failed`, so a game shows only what it plays offline.

A project lists the backends as with any module: `online_services = ["nakama", "null"]`. Without a
`url`, `nakama` can't be made, and the game falls back to `null`.

The runtime's `OnlineServices` holds the project's module, sends its requests through the
platform, and gathers its events once a frame.

### Matchmaking in Nakama's server code

Nakama's built-in matchmaker pairs players over its WebSocket, and knows nothing of dedicated
servers. The engine's matchmaking is a Lua module for Nakama instead, `tools/online/modules/dream.lua`,
called as RPCs over HTTP:

- `dream_find_match` and `dream_match_status`, for a player: join the queue of a mode, and ask
  again until a match is found;
- `dream_cancel_match`;
- `dream_server_heartbeat`, for a server, every five seconds and whenever its players change: its
  id, address, port, key, mode and players. It is called with Nakama's HTTP key, which players
  don't have, so a player can't offer a server.

When two players of a mode wait and a server of that mode was heard from in the last 15 seconds
and has no players, both are given its address, port and key, and the server is held for 30
seconds for them to arrive. Its state is one storage object, written only if unchanged since it was
read, so calls at the same time take turns. Lua needs no build step; Nakama loads it from its
modules folder.

A player's game checks the server by the key matchmaking gave (`Network::set_server_key`), so a
player is never put on a server pretending to be another.

### Running it

`tools/online/docker-compose.yml` runs Postgres, Nakama with the module, and two of `arcade_duo`'s
servers, which offer themselves at the machine's address (`PUBLIC_ADDRESS`). The headless platform
sends HTTP requests too, so a server in a container reaches Nakama; the server image has libcurl for
it. The system's HTTP clients that the sdl3 platform had (WinHTTP, libcurl on Linux, NSURLSession
on Apple) moved into an in-house library, `system_http`, which both platforms use, since a module
may not use another's code. It is shared plumbing, not a feature with third-party alternatives, so
ADR 0022's freeze of the in-house libraries doesn't apply to it. Android's client, Java's, needs
SDL's Java environment and stays in the sdl3 platform.

Debug Android builds allow plain HTTP (`usesCleartextTraffic`, in a manifest for debug builds
only), so a phone reaches Nakama on a computer of the local network during development. Release
builds reach services only over HTTPS.

### The sample and CI

`arcade_duo` has "Play online", shown when the project has online services. A dedicated server
offers itself when it starts, at `[duo] public_address`. `dream_arcade_duo_online_check` plays a
match found through the `local` backend: a server and two guests in one program, each guest
checking the server's key. CI's online job runs the compose file with the server image, and two
guests in one program find their server through Nakama and play the match.

## Consequences

- A game can be played over the internet without typing an address, through services a studio runs
  itself, under a license that allows it.
- The client side is plain HTTP requests, which every platform already has, with no WebSocket
  client. Asking each second costs a request a second per waiting player, which is fine for
  matchmaking but not for chat or presence; those wait for a WebSocket transport.
- The matchmaking is simple: two players of a mode, first come, first served, onto the first free
  server. Skill, regions, parties and lobbies are not there yet; they are Nakama server code, and
  change nothing in the engine.
- Player-hosted matches over the internet need a relay for players behind NAT, which is still
  missing.
- iOS and macOS refuse plain HTTP by default (App Transport Security): a Nakama for them must be
  on HTTPS.
- Store services (Steam, Epic, Google Play, Game Center) can be backends of the same interface, as
  game modules (ADR 0083).
