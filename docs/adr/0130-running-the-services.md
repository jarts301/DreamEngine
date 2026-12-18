# 0130. Running the online services for real players

- Status: Accepted
- Date: 2026-12-18

## Context

Nakama, its database, the relay and a game's servers ran through `tools/online/docker-compose.yml`
on one machine, for development and CI. That file isn't fit for players on the internet:

- Its secrets were on command lines, where `docker inspect` and process lists show them, and
  programs logged every setting they were given, secrets included.
- Nothing put HTTPS in front of Nakama, made backups, or said when something was down.
- A server or the relay whose main loop hung looked alive to Docker.
- There was one relay, so players far from it had a slow match.
- A host took any number of connections that never finished connecting. Each one costs a key
  exchange and memory until it times out. One address could open thousands.

This is the first half of issue #127, the work in the engine and its tools; the other half is
setting up a copy with a cloud provider and playing on it from phones on mobile data.

## Decision

### Limits on new connections

A new transport layer, `ConnectionGate`, sits under everything else in `Network`, next to the
real transport, with `[network.connections]`'s limits:

- `attempts_per_minute` (60): new connections from one address, a minute's worth at once. An IPv6
  address counts by its first 64 bits, the network a home or phone is given, since a player can
  take any address in it.
- `handshakes` (64): connections still connecting at once.
- `handshake_seconds` (15): a connection that hasn't finished connecting by then is dropped.

A connection over a limit is disconnected before any layer above hears of it, so it costs no key
exchange. One that takes too long is dropped, and the layers above hear Disconnected. A connection
counts as connecting until `Network` reports it Connected, after the encryption's keys and the
reconnecting layer's hello, or comes Back to its session. The relay, which has neither, admits a
player itself once it asks to host or join (`Network::set_admission(Admission::ByGame)` and
`admit()`). Connections a program opens itself are never limited. The `enet` transport now gives
the address of a peer that connected, which the gate needs.

The relay takes 600 a minute from one address and 256 at once, since many phones share an address
behind a carrier's NAT.

### Secrets out of command lines and logs

- `DREAM_SETTINGS_FILES` names TOML files, separated by semicolons, whose settings go over the
  game's before `DREAM_SETTINGS` and the command line. A container is given its secrets as files,
  as Docker's and Kubernetes' secrets are, and they never appear in its configuration.
- Logs name every setting given at start, but show `(hidden)` for the value of any whose key has
  "key", "secret", "password" or "token" in it.

### Health

The headless platform writes `[platform.headless] health_file` every 5 seconds while its main loop
runs. `tools/server/Dockerfile` sets it to `/tmp/dream-health` and has a `HEALTHCHECK` that fails
when the file is 30 seconds old. So every server and relay built from it is unhealthy within half a
minute of hanging or stopping, and Docker or a cloud's container service can replace it.

### Relays in several regions

- A relay's `[relay] code_prefix`, up to two of the code letters, starts every room code it makes.
  So a room's code says which relay it is on.
- `online_services::Relay` describes one: region, prefix, address and port. `pick_relay` chooses
  the one whose prefix starts the room to join; else the one in the region asked for; else the
  first.
- `request_relay_ticket(region, room)` asks for a ticket for that relay. `RelayTicket` gives its
  address and port in `match`, and its region in `text`. Empty means the game's own
  `[network.relay]`, as before.
- `Network::use_relay(address, port)` uses that relay from the next host or join.
- Nakama's module reads its relays from `DREAM_RELAYS`, as `<region> <prefix> <address>:<port>`
  separated by semicolons. The format has no commas, which `--runtime.env` might split at. The
  local backend reads `[online_services.local.relays.<region>]`.
- `arcade_duo` asks for the room's relay when it joins, hosts in `duo.relay_region`, and uses the
  relay it is given.

### Production files

`tools/online/production` holds what a real copy runs, separate from the development compose file:

- `services.yml`: Postgres, Nakama and Caddy, which gets a certificate for `DOMAIN` and is the only
  way in. Nakama's console listens on this machine only. Every service rotates its logs.
- `relay.yml` and `servers.yml`, for machines of their own in each region.
- `make-secrets.sh`, which writes every secret into `./secrets` once. Each machine gets only the
  secret it uses, and changing one needs no new game build.
- `nakama.sh`, which joins Nakama's secrets into its configuration inside the container.
- `backup.sh` and `restore.sh`, for copies of the database every few hours, kept for some days.
- `check.sh`, which cron runs: it checks every container's health and Nakama's certificate, and
  posts to a webhook when something is wrong.

`docs/guides/hosting.md` walks through it.

## Consequences

- A host, server or relay drops floods of connections cheaply, and a game sets the limits in
  `[network.connections]`.
- Secrets live in files the compose files mount, and stay out of logs and command lines. Nakama's
  database password still appears in the migration's command line inside its container while it
  runs.
- Containers built from the engine's Dockerfile report their health.
- A game can have relays near its players, and a room's code finds its relay.
- `OnlineService::request_relay_ticket` takes a region and a room. Backends of other people must
  change their override. Games calling `OnlineServices::request_relay_ticket()` need no change.
- The production files are untested against a cloud provider until #127's second half sets one up.
  CI checks the hand-out of a relay, its code prefix, and the module's answers through the
  development compose file.
