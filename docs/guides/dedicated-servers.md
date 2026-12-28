# Dedicated servers

A dedicated server is a game's host without a player: it runs the world and the others join it, as
they join a player who hosts ([Networking](networking.md)). It runs on a machine that is always on,
at an address players can reach, usually a Linux server in a container. This guide covers building
one, running it on your computer and in Docker, and hosting it. The design is in ADR
[0117](../adr/0117-dedicated-servers.md).

> **What the internet needs.** Game traffic is encrypted, and players can check they reached your
> server by its key (ADR [0118](../adr/0118-encrypted-transport.md)). Matchmaking can hand players
> your servers, with their keys ([Online services](online-services.md)), but a public server still
> takes any player who has the game, and anything they send is checked only by the game's own code.

## In short

```toml
# dream.toml: what the server has apart from the game.
[server.app]
max_fps = 60        # sleep between frames; a server draws nothing

[server.mygame]
role = "server"     # the game's own setting, which tells it to host without a player

[modules.server]
platform = ["headless"]
input_device = ["null"]
rhi = ["null"]
renderer = ["null"]
audio = ["null"]
ui = ["null"]
texture_decoder = ["null"]
physics3d = ["jolt"]
net_transport = ["enet"]
net_replication = ["snapshot"]
```

```cmake
dream_add_game(my_game SOURCES ... CONFIG dream.toml ASSETS assets SERVER)
```

That builds `my_game_server` next to `my_game`, and `my_game_server_package`, a folder with the
program and its `assets.pak`.

## The server's build

`SERVER` builds the game's sources again with the modules in `[modules.server]`, on Windows, macOS
and Linux. List a module for every interface the game uses: the null ones for what a server doesn't
have, and the game's own for what it simulates, such as its physics. The `headless` platform has no
window or input; it reads assets from `assets.pak` beside the program, or its `assets` folder, and
writes user files, such as saves, to a `data` folder beside it:

```toml
[server.platform.headless]
assets = "assets.pak"     # or a folder; relative paths are from the program's folder
data = "/var/lib/my_game" # where save files go
```

The values in `[server]` are put over the rest for the server alone, so `[server.app]` is its
`[app]`. Set `max_fps` there: without a display to wait for, a server otherwise runs frames as fast
as it can. Its fixed steps run at the game's `fixed_rate`, as a host's do.

The game's code is the same. It finds out it is a server through a setting of its own, such as
`[server.mygame] role = "server"`, and then hosts without a player: `arcade_duo` calls
`Network::host` with room for two guests and leaves its lobby hidden. Everything else, the null
modules make harmless: drawing draws nothing, sounds play nowhere, and documents load without being
shown.

The server's textures aren't cooked, since it never draws them.

## Settings when it starts

Any setting can be given when the program starts, after its name, as `key=value`:

```sh
./my_game_server duo.port=27016 app.max_fps=30
```

or in the `DREAM_SETTINGS` environment variable, separated by semicolons:

```sh
DREAM_SETTINGS="duo.port=27016;app.max_fps=30" ./my_game_server
```

Secrets go in files instead, which `DREAM_SETTINGS_FILES` names, separated by semicolons: TOML,
as `dream.toml`. A container is given its secrets as files, so they never appear on a command line
or in its configuration (ADR [0130](../adr/0130-running-the-services.md)):

```sh
DREAM_SETTINGS_FILES=/run/secrets/server.toml ./my_game_server
```

```toml
# /run/secrets/server.toml
[online_services.nakama]
http_key = "..."
```

The command line wins over the variable, the variable over the files, and all of them over
`dream.toml`. The log names each setting given, but not the value of one whose key has "key",
"secret", "password" or "token" in it. A value is read as TOML, so
`27016` is a number and `true` a boolean, and as text when it isn't, so `duo.address=10.0.0.5`
needs no quotes. One server image can then run several matches, each on its port.

## On your computer

Build `<game>_server` with the game's usual preset, and run it from its build folder. Ctrl+C stops
it cleanly. Players join it at your computer's address: in `arcade_duo`, type it in the lobby's
field, with `:port` when it isn't the game's usual one, and press Join. A search of the local
network finds it too.

`arcade_duo` also has a check that plays a whole match on the server's modules:
`dream_arcade_duo_server_check` runs a server and two scripted guests in one program.

## In a container

`tools/server/Dockerfile` builds a server for Linux in Ubuntu 24.04 and puts it, alone, into a
small image. The build needs only the nine libraries in `tools/server/vcpkg.json`, at the
engine's vcpkg baseline, so it doesn't build SDL, graphics or sound libraries. With Docker and its
BuildKit, from a game's folder:

```sh
docker build -f "$DREAM_ENGINE_SDK/tools/server/Dockerfile" \
    --build-context engine="$DREAM_ENGINE_SDK" \
    --build-arg TARGET=my_game_server --build-arg PORT=27015 \
    -t my-game-server .
```

or for the engine's sample, from the engine's folder:

```sh
docker build -f tools/server/Dockerfile --build-context engine=. \
    --build-arg TARGET=dream_arcade_duo_server -t arcade-duo-server .
```

The image is for the machine that builds it: x86-64 on most PCs and servers, arm64 on a Mac with
Apple silicon or an Arm server. To build for the other, add `--platform linux/amd64` or
`--platform linux/arm64`; Docker runs the other architecture's build in emulation, which is much
slower.

The first build takes a while, for vcpkg; later ones reuse its libraries. Add a `.dockerignore`
beside the game that leaves out `build/` and `.git`, as the engine's does, or the build sends them
to Docker too.

Run it with its UDP port published, and settings after the image's name:

```sh
docker run -d --name my-game --restart unless-stopped -p 27015:27015/udp my-game-server
docker logs -f my-game      # its log
docker stop my-game         # SIGTERM: it shuts down cleanly
```

Inside, the server is `/server/server`, run as a user that can write only to `/server/data`. Mount
a volume there to keep its files: `-v my-game-data:/server/data`.

Searches of the local network don't reach a server in Docker on a desktop, so join it by address:
your computer's, and the published port.

### The server's key

A server with encryption logs its identity when it starts:

```text
Hosting on port 27015; this host's key is 3f9c...e1
```

With `[server.network.encryption] key_file = "server_key.txt"`, as `arcade_duo` has, it keeps the
key in its data folder and has the same one each start, as long as the volume is kept. Give the key
to players with the address: a player whose `network.encryption.server_key` is set to it refuses
any other server, so no one between them can pose as yours.

```sh
docker run --rm my-game-server duo.role=guests duo.address=203.0.113.5 \
    network.encryption.server_key=3f9c...e1
```

Back up the key file: a new key means players must be given the new one.

A game whose own modules need more libraries adds them to a copy of `tools/server/vcpkg.json`
and points the build at it, with `-DVCPKG_MANIFEST_DIR` in the Dockerfile's configure step.

### Health

The headless platform writes `[platform.headless] health_file` every 5 seconds while the server's
main loop runs. The image sets it to `/tmp/dream-health`, and its `HEALTHCHECK` fails when the file
is 30 seconds old, so a server that hangs or stops is unhealthy in `docker ps` within half a minute,
and a container service can replace it.

### When it crashes

A server that crashes writes a [crash report](../reports/crash-reports.md) to
`/server/data/crash_reports`: why, the last log lines and the stack (ADR
[0157](../adr/0157-server-crash-reports.md)). With a volume mounted at `/server/data`, reports stay
when the container is replaced. `docker logs` shows the reason and the report's name. Copy the
reports out, also from a stopped container, with:

```sh
docker cp my-game:/server/data/crash_reports .
```

The stack is offsets in the program, such as `/server/server(+0x1a2b3c)`, and the program's symbols
turn them into functions and lines. The image doesn't have them, so **keep them each time you build
an image for players**: run the same build command, on the same files, with `--target symbols
--output` and a folder in place of `-t` and the image's name. It takes them from the build just
made:

```sh
docker build -f "$DREAM_ENGINE_SDK/tools/server/Dockerfile" \
    --build-context engine="$DREAM_ENGINE_SDK" \
    --build-arg TARGET=my_game_server --build-arg PORT=27015 \
    --target symbols --output symbols/1.4.0 .
```

Then, with the offsets from the lines that start with `/server/server`:

```sh
addr2line -i -f -C -p -e symbols/1.4.0/server.debug 0x1a2b3c 0x1a2f00
```

On Windows, the Android NDK's `llvm-addr2line` reads the same file. The first lines are the crash
handler's own; the crash is just after them. "Inlined by" names functions that the compiler merged
into one, and a caller's line can be a little after its call. An image and its symbols have the same
build ID, which `readelf -n` shows for both.

To try it, make a server crash on purpose, a few seconds after it starts:

```sh
docker run --name crash-test my-game-server crash_report.simulate=null_pointer
```

Without a container, reports go to `crash_reports` in the folder the server is started from, or
where `[server.crash_report] directory` says.

## Hosting

[Hosting the online services](hosting.md) runs servers beside Nakama and the relay in several
regions. For a server alone, any Linux machine with Docker runs the image: a virtual server from a cloud provider is the usual
choice. On it:

1. Copy the image there, through a registry (`docker push` to one, `docker pull` there) or as a
   file (`docker save my-game-server | gzip > server.tar.gz`, then `docker load`).
2. Open the game's UDP port in the machine's firewall and the provider's.
3. Run it as above, with `--restart unless-stopped`, so it comes back after a crash or a reboot.
4. Give players its address: typed in the game, built into it with `duo.address`'s
   equivalent, or handed out by matchmaking ([Online services](online-services.md)).

To update, build and copy the new image, then `docker stop`, `docker rm` and `docker run` again.
Players in a match at that moment lose it: update between matches.

Without Docker, the package folder runs as it is on a Linux machine with the same or a newer
`glibc` than the one it was built with: copy `<game>_server_package`, and run it under systemd with
`Restart=on-failure`.

A server for many matches at once, started and stopped as players need them, is the job of
matchmaking, in Phase 16's online services.
