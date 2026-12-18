# 0129. Playing only with the same game version

- Status: Accepted
- Date: 2026-12-18

## Context

A game that ships updates has players on several versions at once: the stores roll an update out
over days, and some players never update. Two versions of a game may simulate differently or send
messages the other doesn't read. Under replication a guest of another version misreads the host's
states; under rollback the two programs disagree from the first frame. Until now nothing stopped
them from meeting. A search on the local network found every host, matchmaking paired any two
players of a mode, and a relay room took anyone with its code.

A versus game needs players matched only with the same version. An old version must be told why
it can't play, and the game's services must be able to turn away versions too old to play at all
(issue #126, the second gap of "Keeping matches going on phones" in the versus online release).

## Decision

### One version for the network

The version a game plays online is `[network] version`, and otherwise the game's own,
`runtime::game_version()` (ADR 0048). A release sets that from its tag. `Network` and
`OnlineServices` both read it, and `set_version()` changes it before `initialize`, for checks that
play two versions in one program. A game sets `[network] version` itself when builds that play
together have different versions, such as a fix only one platform needs. The setting then names
what the builds have in common. It is at most 64 characters.

Versions compare with `core::compare_versions`: dotted parts, numbers as numbers (`1.10` is newer
than `1.9`), a missing part as 0, and a prerelease after `-` before its release (`2.0-beta.1` is
older than `2.0`). Only equality decides who plays together. The order only says which side should
update.

### Where versions meet

- **Searches on the local network.** `Network` writes the game a host announces, and the game a
  search looks for, as `<game>@<version>`. A search finds only hosts of its own version. The
  transports needed no change: they already compared the game text.
- **Connecting directly.** The reconnecting layer's hello (ADR 0128) carries the player's version,
  so its protocol is now version 2. A host turns away a player of another version with a new
  message, **Refused**, which carries the host's protocol version and game version, then
  disconnects. The player hears Disconnected, and `Network::version_problem()` says what to do:
  "The host plays version 1.4 and this game is version 1.3: update this game", or "...: the host
  needs an update". With `[network.reconnect] enabled = false` there is no hello, so a direct
  connection isn't checked. Searches, the relay and matchmaking still are.
- **The relay** (ADR 0123). The Join message carries the player's game too, so the relay's
  protocol is now version 3. The relay keeps each room's game and turns away a player of another
  version, saying which side should update, in `relay_problem()`. A player who joins by a code
  needn't name the game. Its version is checked alone.
- **Online services.** `OnlineServices` sends every mode as `<mode>@<version>`: matchmaking,
  servers offered, lobbies made and lobbies looked for. So matchmaking pairs only players of one
  version, and a list of lobbies shows only theirs. The game sees modes as it named them. A lobby
  of another version joined by its code is left at once, and the game hears Failed: "That lobby
  plays version 1.3 and this game is version 1.4". The backends need no change for this. They
  match modes as text, as before.

### Versions too old to play

The services can name the oldest version they take. Signing in, a game older than that hears the
new event **UpdateRequired**, whose `text` is the oldest version, and doesn't sign in.
`OnlineServices::update_required()` keeps it for the game's menu. A game that gives no version is
never told.

- The local services read `[online_services.local] oldest_version`.
- With Nakama, the game sends its version in `dream_hello`, and the module compares it with the
  runtime setting `DREAM_OLDEST_VERSION`, which the compose file fills from `OLDEST_VERSION`. A
  server checking a player sends no version, so an old player already in a match isn't refused
  there.

`online_services::Context` gains `version`, so each backend knows the game's.

## Consequences

- Players of different versions never meet by searching, matchmaking, lobbies or the relay, and one
  who connects directly to a host of another version is turned away with the reason.
- An update the services require reaches players at sign-in, with the version to update to.
- The reconnecting protocol is version 2 and the relay's version 3. Engines before this change and
  after it don't play together, and a relay must be updated with its players. Mode strings in
  Nakama carry `@<version>`, so a Nakama module that reads modes must strip it. The engine's
  `dream.lua` doesn't read them.
- A game whose builds all report no version (no `VERSION` and no release tag) plays as before:
  every build has the same empty version.
- arcade_duo's `versions` check plays a guest on 0.9 against a host on 1.0: the host turns it away
  with the reason, and the local services tell it to update. `tools/online/test_module.py`, given
  `--oldest-version`, checks which versions the Nakama module tells to update, and CI gives it one.
