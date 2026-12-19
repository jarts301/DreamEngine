# 0131. Ranked play: results, ratings, history and leaderboards

- Status: Accepted
- Date: 2026-12-19

## Context

Matchmaking paired the first two players waiting for a mode, whatever their skill, and nothing
recorded who won. A versus game needs more than that (issue #129):

- Results that a player can't fake: a game reports them, but a player's own game can be changed.
- A skill rating for each player, and matchmaking that pairs close ratings, but doesn't make anyone
  wait forever.
- A leaderboard ranked by rating, each player's recent matches, and a rematch that doesn't go back
  through matchmaking.

This is the first half of #129, the online services. The other half is a ranked mode in
`samples/arcade_duo`, with an end to its matches, a results screen and rematches.

## Decision

### Only dedicated servers report results

A ranked match is played on a dedicated server, which runs the game's rules, and only the server
reports its result: `report_result(scores)`, each player's account and score. Nakama checks it
like a server's other calls, with the runtime's HTTP key, which players never have. The services
take a result only for a match they made, on that server, for exactly those players, within three
hours, and only once. So a server can't rate players it never hosted together, and no one can
replay a win.

Matches hosted by a player, on a local network, through the relay or a lobby, aren't ranked. The
host is a player, so its result is a player's word. Asking both players to agree doesn't help
either: a cheater who loses just disagrees, and their opponent's win never counts.

### Glicko-2

Ratings use Glicko-2 (Glickman, 2013) rather than Elo. A rating comes with how sure it is: a new
player is 1500 and unsure, so their first matches move them far, and they settle near their level
within a few matches instead of dozens. Each match is a rating period, the usual choice for online
games. With more than two players, each is rated against each other one, a higher score winning.
The deviation stays between 30 and 350, so a player who stops improving or getting worse can still
move.

The formulas are in `online_services/ratings.h` for the engine's backends and in the Nakama
module in Lua. Both are tested against the paper's worked example, and `test_module.py` checks
Nakama's answers against a third copy in Python.

### Matchmaking by rating

Which modes are ranked is the services' setting, never the game's: Nakama's `DREAM_RANKED_MODES`,
or `[online_services.local] ranked_modes`. Ratings are kept for each mode as the game names it,
the same for every version of the game. Ranked players are paired the longest waiting first, each
with the longest waiting player whose rating is close enough: 100 apart at first, and 25 more for
each second both have waited (`DREAM_RATING_GAP`, `rating_gap` and `rating_gap_per_second`). So
two players 400 apart meet after 12 seconds if no one closer comes. Other modes are paired as
before.

### History, leaderboards and rematches

Each player keeps their last 20 ranked matches, with every player's score and rating before and
after. A leaderboard lists a mode's players by rating, the best first, or the ones around a player.
A server asks for a rematch with `request_rematch(players)` after reporting: the services make
another ranked match for the same players on the same server, which it reports like the first.
Collecting each player's wish to play again is the game's, since only it knows what a rematch is.

### In Nakama

The module keeps the matches it made in its matchmaking object. It keeps each mode's ratings in one
storage object, like names and friends, and each player's history in an object of their own.
Nakama's own leaderboards would scale further, but they keep one number for each player, not a
rating with its deviation, and the module's object is read with calls already tested.

## Consequences

- `OnlineService` gains `ranked()`, `report_result`, `request_rematch`, `request_match_history`
  and `request_leaderboard`, with defaults that do nothing, and `Event` gains `results`, `history`
  and `leaderboard`. `nakama` and `local` have them all; the runtime answers `Failed` for a module
  without them.
- A mode's ratings are one object, read by every ranked search and leaderboard, which suits a game
  of a few thousand ranked players, as the social object does.
- Ratings don't decay for players who stop playing, and there are no seasons or resets.
- A server that crashes before reporting leaves the match unrated.
