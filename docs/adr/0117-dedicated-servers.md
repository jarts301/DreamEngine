# 0117. Dedicated servers: the headless platform, server builds and a Linux container

- Status: Accepted
- Date: 2026-12-15

## Context

In Phase 16's first two steps (ADR 0114, 0115) one player hosts: their game runs the world, and
the other joins. That is enough on one network, but a match over the internet wants a host that
is always on, reachable at a known address, and not a player's phone: a dedicated server. The plan
for the phase was that the host's code is what runs there.

The engine had what a program without a display needs only for tests. The `null` platform has no
files and quits after a set number of frames; the null graphics, audio, input and interface modules
do nothing, which a server wants. Nothing built a game without its window, nothing gave a running
program settings other than its `dream.toml`, and Linux, where servers run, had never been built.

## Decision

### The headless platform

`modules/platform/headless`, a backend of the `platform` interface for servers. It has no window,
input or display, but real files: assets from `assets.pak` next to the program, or else its
`assets` folder, and user files in a `data` folder there (`[platform.headless] assets` and `data`
change them). It runs until Ctrl+C, SIGINT or SIGTERM, which `docker stop` and systemd send, and
those ask the game to quit, so it shuts down as a closed window would. Its log reaches standard
output as it is written. `frame_limit` stops it after that many frames, for checks.

### Server builds

`dream_add_game(... SERVER)` also builds `<name>_server`, on Windows, macOS and Linux: the same
sources, with the modules in the configuration's **`[modules.server]`** table, and the values in
its **`[server]`** table put over the others, so `[server.app] max_fps = 60` is the server's
`app.max_fps`. A game tells it is a server from its own settings, as `arcade_duo` reads
`[server.duo] role = "server"`. Its textures aren't cooked, since a server never draws them, and
`<name>_server_package` is a folder with the program and `assets.pak`.

`DREAM_SERVERS_ONLY` builds only the servers, of the games that have one, and of the tools only
`dream_pack`. Its libraries are those in `tools/server/vcpkg.json`, seven of the engine's, at the
engine's vcpkg baseline (a test keeps the two in step): no SDL, graphics, sound or fonts. The
`linux-server` preset sets both on Linux.

### Settings at the start

A program reads settings given when it starts, put over its configuration: `key=value` arguments,
such as `duo.port=27016` or `duo.address=203.0.113.5`, and the same in the `DREAM_SETTINGS`
environment variable, separated by semicolons, with the command line winning. A value is read as
TOML, and as text when it isn't, so addresses need no quotes. One server image then runs any
number of matches on different ports, configured by whatever starts it. Arguments without `=`
stay the program's own, as the editor's project folder does.

### The container

`tools/server/Dockerfile` builds a game's server in Ubuntu 24.04 with vcpkg at that baseline, and
copies only the program and `assets.pak` into a second Ubuntu image, run as a user without rights,
which can write only to `/server/data`. Its build context is the project, and the engine's folder
or SDK is a second build context named `engine`, so the same file builds the engine's samples and
a game made with `dream new`. vcpkg's built libraries are kept in a build cache between builds.

### The sample

`arcade_duo` gets `dream_arcade_duo_server`. Players have seats, 0 and 1, rather than being the
host and the guest: a player's host is seat 0 and its guest seat 1, and a server gives its two
guests a seat each, in the order they join, and a fresh round when both have left. The lobby has a
field for an address, with an optional port, as a server on the internet or in a container isn't
found by a search of the local network.

Its new check, `dream_arcade_duo_server_check`, runs a server and two guests in one program on the
server's modules, through ENet on 127.0.0.1 at 150 ms round trips and 5% loss: both guests' crates
must settle where the server's are, and both must score. CI builds the container on Linux and
plays a match against it from a second container of the same image, as two scripted guests
(`duo.role=guests`).

## Consequences

- A game gets a server by adding `SERVER` and a `[modules.server]` table. Its code runs there
  unchanged, with null modules for what a server doesn't have; code that needs to know reads its
  own setting, as `arcade_duo`'s role.
- The server runs the same fixed steps as a host, sleeping between frames at `[server.app]
  max_fps`; without it, a server with the null graphics module would spin a core.
- Linux builds now in CI, for servers. A Linux build of games that draw, and Linux as a tested
  platform, stay in Phase 15.
- Traffic is not encrypted yet (step 6), and there are no accounts or matchmaking (step 4): a
  public server takes any connection that speaks the game's protocol. The guide says so.
