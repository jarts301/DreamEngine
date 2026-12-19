# 0132. A ranked mode in arcade_duo

- Status: Accepted
- Date: 2026-12-19

## Context

ADR 0131 gave the online services ranked play: ratings, results that only dedicated servers
report, rematches, history and leaderboards. No game used them, and `arcade_duo`'s matches never
ended: players knocked crates down until someone pressed Restart. Issue #129 is done when a sample
has a ranked mode whose results change ratings, checked locally and through Nakama in CI.

A ranked match needs what a casual one doesn't: an end everyone agrees on, scores the players
can't clear, a server that knows each player's account, and a way to tell the players their new
ratings.

## Decision

### A mode of its own, on servers of their own

Ranked matches are the mode `duo_ranked`, and casual ones stay `duo`. A server plays one mode,
`[duo] mode`, so ranked matches have servers of their own: `tools/online` and `production/servers.yml`
run a third server, `server-ranked`, with `duo.mode=duo_ranked`. The services decide whether the
mode is ranked (`RANKED_MODES`, which now names `duo_ranked` by default); if they don't rank it,
its matches still end and the players see why they weren't rated.

Making `duo` itself ranked would have rated every casual match, lobby and friend's game, and
changed how matchmaking pairs them.

### The server ends the match and reports it

A ranked server starts a match once both players are there, and tells them its length. The match
ends after `[duo] match_seconds`, 90 by default, or once every crate is down. After it ends, throws
and hits don't count, and Restart is refused.

The server knows each player's account from the session token they send when they join, which it
already checks for bans (ADR 0122). It reports both scores by account, and sends the players each
one's rating before and after, by seat. A server that doesn't know both accounts, or whose report
the services refuse, sends the players the reason instead.

A player who leaves a running match, after the time to reconnect (ADR 0128), loses it: their score
is reported as -1, below any real one.

### Rematches on the same server

Each player can ask for a rematch on the results screen, and the other sees that they did. Once
both have asked, the server asks the services for the rematch and starts a new match on a fresh
world. A match that wasn't rated has an unrated rematch, without the services.

### Screens

The lobby has "Play ranked" and "Standings", shown only with online services that have ranked
play. The results screen shows who won, each rating change, and Rematch and Leave. The standings
show the player's last ten ranked matches and the leaderboard, at the top or around them. The HUD
counts down the match's seconds, and hides Restart.

### Checks

The check `ranked` plays a server and two guests in one program with the local services, which
rank `duo_ranked`: a ten-second match, both rated, a rematch, another rated match, then the first
guest's history, the leaderboard's top and the part around it. CI runs the same two guests against
the ranked server through Nakama.

## Consequences

- `arcade_duo` has a `[duo] mode` and `match_seconds`, and four new messages: `MatchStart`,
  `MatchOver`, `Results` and `Rematch`.
- Hosting the services runs one more server for ranked matches, on UDP 27017.
- Ranked matches are only on dedicated servers, so players who host for each other, or play
  through the relay, play casual matches.
- A player who closes the game during the results screen leaves the other's rematch request
  unanswered; Leave takes the other back to the lobby.
