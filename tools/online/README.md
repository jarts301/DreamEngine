# Online services for DreamEngine games

Nakama, with the engine's matchmaking module, and a game's dedicated servers, for Docker Compose
(ADRs [0119](../../docs/adr/0119-online-services.md) and
[0122](../../docs/adr/0122-accounts-friends-lobbies.md)).

| File | What it is |
|---|---|
| `docker-compose.yml` | Postgres, Nakama 3.43 with `modules/`, and two of `arcade_duo`'s servers |
| `modules/dream.lua` | Matchmaking: puts two players of a mode, or a lobby, on a free server, and gives them its address and key; names, friends and what they do, lobbies with chat, and bans |

From the engine's folder, with the server image built
([Dedicated servers](../../docs/guides/dedicated-servers.md#in-a-container)):

```sh
PUBLIC_ADDRESS=192.168.1.20 docker compose -f tools/online/docker-compose.yml up -d
```

[Online services](../../docs/guides/online-services.md) explains using it from a game, the
settings, and hosting it with your own secrets behind HTTPS.
