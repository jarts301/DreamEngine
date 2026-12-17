# Online services for DreamEngine games

Nakama, with the engine's matchmaking module, a game's dedicated servers and the relay, for Docker
Compose (ADRs [0119](../../docs/adr/0119-online-services.md),
[0122](../../docs/adr/0122-accounts-friends-lobbies.md) and [0123](../../docs/adr/0123-relay.md)).

| File | What it is |
|---|---|
| `docker-compose.yml` | Postgres, Nakama 3.43 with `modules/`, two of `arcade_duo`'s servers, and the relay, `dream_relay` |
| `modules/dream.lua` | Matchmaking: puts two players of a mode, or a lobby, on a free server or its owner's room on the relay, and gives them its address and key; names, friends and what they do, lobbies with chat, bans, and tickets for the relay |
| `test_module.py` | Tests the module's calls against a running Nakama, with Python alone: `python tools/online/test_module.py` |

From the engine's folder, with the server and relay images built
([Dedicated servers](../../docs/guides/dedicated-servers.md#in-a-container),
[the relay](../../docs/guides/online-services.md#the-relay)):

```sh
PUBLIC_ADDRESS=192.168.1.20 docker compose -f tools/online/docker-compose.yml up -d
```

Services can be started alone, such as `up -d database nakama relay` for players hosting through
the relay with no server.

[Online services](../../docs/guides/online-services.md) explains using it from a game, the
settings, and hosting it with your own secrets behind HTTPS.
