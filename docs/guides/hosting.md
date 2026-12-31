# Hosting the online services

What a game's online services need to run for real players: Nakama behind HTTPS, its database
backed up, relays and dedicated servers near players, secrets kept out of files in the repository
and out of logs, and something that says when a part is down (ADR
[0130](../adr/0130-running-the-services.md)). `tools/online/production` has the files. This guide
puts them on virtual machines from a cloud provider, but any Linux machines with Docker will do.

`tools/online/docker-compose.yml` stays what it was: everything on one machine, for development
and CI ([Online services](online-services.md#running-nakama)).

## What runs where

| Machine | Compose file | Runs | Open to the internet |
|---|---|---|---|
| One, for the services | `services.yml` | Postgres, Nakama with `tools/online/modules`, Caddy for HTTPS, backups | TCP 80 and 443 |
| One or more for each region, for relays | `relay.yml` | `dream_relay` | UDP 27100 |
| One or more for each region, for servers | `servers.yml` | The game's dedicated servers | Their UDP ports, 27015 and 27016 for `arcade_duo`, and 27017 for its ranked matches |

A small game can run everything on one machine: start all three files there. Nakama's console,
on TCP 7351, listens only on its own machine. Reach it through an SSH tunnel,
`ssh -L 7351:127.0.0.1:7351 <machine>`, then http://127.0.0.1:7351.

Each machine needs Docker with Compose, and a copy of the engine's `tools/online` folder. Clone the
repository or copy the folder. Build the relay's and the game's images as
[Dedicated servers](dedicated-servers.md#in-a-container) says, and push them to a registry the
machines can pull from. Or build them on each machine.

## 1. A name for Nakama

Point a DNS name, such as `online.example.com`, at the services machine's public address. Caddy
gets a certificate for it from Let's Encrypt the first time it starts, and renews it. Port 80 must
be open for that. Games then use:

```toml
[online_services.nakama]
url = "https://online.example.com"
server_key = "..."              # From secrets/nakama.yml, step 2.
```

Release builds on phones and Apple's platforms refuse plain HTTP, so this is needed even for a
test with phones.

## 2. Secrets

On the services machine, in `tools/online/production`:

```sh
cp example.env .env          # Then fill it in: DOMAIN, RELAYS, ...
sh make-secrets.sh
```

`make-secrets.sh` writes `./secrets`, readable only by you:

| File | What it is | Goes to |
|---|---|---|
| `database_password` | Postgres's password | The services machine |
| `nakama.yml` | Nakama's server key, session keys and the console's password | The services machine |
| `nakama_http_key` | The key servers offer themselves with | The services machine |
| `relay_secret` | What Nakama signs relay tickets with | The services machine |
| `relay.toml` | The relay's `[relay] secret` | Each relay machine's `secrets/` |
| `server.toml` | Servers' `[online_services.nakama] http_key` | Each servers machine's `secrets/` |

Copy each to its machines with `scp`, never through the repository: `.gitignore` keeps `secrets/`,
`backups/` and `.env` out of it. Compose gives them to the containers as files. The engine's
programs read theirs through `DREAM_SETTINGS_FILES`, and don't show any secret's value in their
logs ([Dedicated servers](dedicated-servers.md#settings-when-it-starts)).

The server key in `nakama.yml` goes into the game. It identifies the game rather than guarding
anything: anyone with the game has it. The other secrets guard everything. Games don't need a new
build when one of those changes.

To change one, delete its file and run `make-secrets.sh` again. A new `relay_secret` also goes into
`relay.toml`, and a new `nakama_http_key` into `server.toml`: copy those to their machines. Then
start again what uses it, on each machine, since `up -d` alone leaves running what was running, with
the old secret:

```sh
docker compose -f services.yml up -d --force-recreate   # And relay.yml or servers.yml there.
```

That ends the matches the servers and the relay are carrying. Postgres keeps the password it first
started with, so tell it a new `database_password` before that:

```sh
echo "ALTER USER postgres PASSWORD '$(cat secrets/database_password)'" |
  docker compose -f services.yml exec -T database psql -U postgres
```

### Store accounts

Only for a game whose players link a store account
([Online services](online-services.md#getting-a-player-back-on-another-device)). Add the store's part to
`secrets/nakama.yml`, then restart Nakama:

```yaml
google_auth:
  # The whole JSON file of the "game server" credential from the Play Console, on one line.
  credentials_json: '{"web":{"client_id":"...","client_secret":"...", ...}}'
social:
  steam:
    app_id: 480
    publisher_key: "..."
  apple:
    bundle_id: "com.example.game"
```

**Don't take Google accounts without `credentials_json`**: Nakama then can't check that a proof was made
for your game, and one made for another game could sign in here.

### Deleting a player who asks

Google Play wants players to be able to ask from a web page too. With their player id, which the game can
show them, on the services machine:

```sh
curl "https://nakama.example.com/v2/rpc/dream_account_delete?http_key=$(cat secrets/nakama_http_key)&unwrap" \
  -H "Content-Type: application/json" -d '{"player":"<the player's id>"}'
```

It can't be undone. Check first that the player is the one asking.

## 3. The services

```sh
docker compose -f services.yml up -d
docker compose -f services.yml logs -f nakama
```

Then check `https://online.example.com/healthcheck` answers `{}`.

`OLDEST_VERSION` in `.env` turns away games too old to play
([Game versions](online-services.md#game-versions)), and `RANKED_MODES` names the modes matched by
skill rating, whose servers report results ([Ranked play](online-services.md#ranked-play)). Change
them, then `up -d` again.

## 4. Relays, one in each region

On each relay machine, in `tools/online/production`, with `secrets/relay.toml` copied there:

```sh
cp example.env .env           # RELAY_CODE_PREFIX, and RELAY_IMAGE
docker compose -f relay.yml up -d
```

Players connect directly from the addresses the relay sees them at (ADR
[0134](../adr/0134-direct-connections.md)), so publish its port as `relay.yml` does, which keeps
players' addresses, and put nothing in front of it that changes them. Update relays before the
games that use them.

Each relay makes room codes that start with its own `RELAY_CODE_PREFIX`, one or two of the
letters and digits codes use (`ABCDEFGHJKMNPQRSTUVWXYZ23456789`). Then list every relay in the
services machine's `.env`:

```sh
RELAYS=europe E relay-eu.example.com:27100; americas A relay-us.example.com:27100
```

and run `docker compose -f services.yml up -d` there. A player hosting gets the relay of the
region the game asks for, with `request_relay_ticket(region)`, or the first. A player joining a
room gets the relay its code starts with
([Online services](online-services.md#relays-in-several-regions)).

## 5. Servers, one machine or more in each region

On each servers machine, with `secrets/server.toml` copied there:

```sh
cp example.env .env           # DOMAIN, PUBLIC_ADDRESS, SERVER_PREFIX, SERVER_IMAGE
docker compose -f servers.yml up -d
```

Each server offers itself to Nakama over HTTPS. `PUBLIC_ADDRESS` is where players reach it.
`SERVER_PREFIX` keeps its servers' ids apart from those of other machines. `servers.yml` runs two
of `arcade_duo`'s servers. A game copies it, with its own settings after the image and one
service for each match the machine plays at once.

## 6. Watching it

- **Health.** Every container has a health check. Postgres and Nakama answer theirs. Servers and
  the relay write a health file while their main loop runs, and are unhealthy half a minute after
  it stops. `restart: unless-stopped` brings back what crashes.
- **Logs.** `docker compose -f <file> logs <service>` shows them. Each service keeps up to 50 MB.
  The relay logs its rooms, players, refused players and connections each minute:
  `connecting=`, `turned_away=` and `timed_out=` show floods of connections.
- **Crashes.** A server or relay that crashed leaves a report in its volume, under
  `/server/data/crash_reports`, and starts again. Copy the reports with
  `docker compose -f servers.yml cp server-1:/server/data/crash_reports .`, and read them with the
  symbols kept from the image's build
  ([Dedicated servers](dedicated-servers.md#when-it-crashes)).
- **Alerts.** `check.sh` checks every container of the files given, Nakama over HTTPS, and that
  its certificate is good for a week more. A Docker that doesn't answer is a problem too. With
  `ALERT_WEBHOOK` in `.env`, it posts what is wrong there; Slack and Discord webhooks take it. Run
  it from cron on each machine:

  ```sh
  */5 * * * * cd /srv/dream/tools/online/production && sh check.sh services.yml
  ```

## 7. Backups

`services.yml`'s backup service copies the database into `./backups` every `BACKUP_HOURS` (6), and
keeps `BACKUP_DAYS` (14) days of copies. Copy `./backups` off the machine too, such as to a storage
bucket with the provider's command-line tool from cron. A backup goes back with:

```sh
sh restore.sh backups/nakama-20261218-060000.dump
```

which stops Nakama, replaces the database with the copy, and starts Nakama again.

## Limits on connections

Servers and the relay drop floods of new connections before spending anything on them
([Networking](networking.md#limits-on-new-connections)). A game's server takes 60 connections a
minute from one address, and 64 connecting at once. The relay takes 600 and 256, since many
phones share an address behind a carrier's NAT. Change them in `[network.connections]`.

## Updating

- **Nakama's module:** copy the new `tools/online/modules` and `docker compose -f services.yml
  restart nakama`. Back the database up first, as the older module may not read what the newer one
  writes: `docker compose -f services.yml restart backup` makes a copy at once, which its log names.
  The first start with the module of ADR [0151](../adr/0151-a-record-for-each-player.md) gives each
  player a record of their own, and says in Nakama's log how many. Open lobbies and searches end.
- **The relay or servers:** pull or build the new image, then `docker compose -f <file> up -d`.
  Matches on a server end when it restarts, so update between them. A relay's rooms wait for their
  hosts to come back for 30 seconds ([Networking](networking.md#when-a-player-drops)).
- **Nakama or Postgres:** change the image in `services.yml` after a backup, then `up -d`. Nakama
  brings the database up to date as it starts.

## What is not here yet

- Starting and stopping servers as players need them, or a cloud's container service doing it.
  The compose files run a fixed number.
- More than one Nakama, for a game too big for one machine.
- These files haven't run with a cloud provider yet. Setting a copy up there, and playing on it
  from phones on mobile data, is the second half of
  [#127](https://github.com/jarts301/DreamEngine/issues/127).
