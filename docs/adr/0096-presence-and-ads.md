# 0096. Store services: presence and ads

- Status: Accepted
- Date: 2026-12-10

## Context

[ADR 0094](0094-store-services.md) and [ADR 0095](0095-leaderboards-and-cloud-saves.md) gave
four store interfaces their shape: requests start, results arrive as events at a once-a-frame
`poll`. These are the last two of them. Presence is what friends see the player
doing, in Steam's friends list or Discord: a status the game sets as it changes, with nothing to
answer. Ads come from an ad network such as AdMob, as banners, full-screen ads between levels, and
rewarded ads that the player chooses to watch for something in the game. A network often has no
ad to give, a full-screen ad covers the game while it shows, and where the law asks for it, ads may
be chosen from what is known of the player only with their consent.

## Decision

- **`presence::PresenceService`**: `set_status` with a `Status` (two lines, `details` and
  `state`, a start time for an elapsed clock, and a party's size), and `clear`. Stores limit how
  often a status changes, so a backend sends at most one update per poll, the last one set,
  answered with `Shown`, `Cleared` or `Failed`. A game can set it whenever its state changes and
  never think about the limit.
- **`ads::AdService`**: `load(placement)`, `show(placement)` and `hide(placement)` for banners,
  answered with `Loaded`, `Shown`, `Rewarded`, `Closed` and `Failed`. A placement is a place in
  the game where an ad goes; its format and reward are set where the network's are, in its
  dashboard or the configuration, so the game names only the placement and grants what
  `Rewarded` says. A full-screen ad covers the game from `Shown` to `Closed`, when the game pauses
  play and sound, and must be loaded again before it shows again. One full-screen ad shows at a
  time.
- **Consent is the game's to give.** `set_personalized(bool)` says whether ads may be chosen from
  what is known of the player; it is false until set, so ads are never personalized by default.
  `Loaded` says whether its ad was. Phase 15's consent step will ask the player and set it; a
  game written now calls it from its own setting, and doesn't change then.
- **The engine's backends:**

  | Backend | Presence | Ads |
  |---|---|---|
  | `null` | Shows nothing, answers nothing | Nothing loads; loading and showing fail |
  | `local` | Logs the status and keeps it in `user:/presence_local.txt`; `[presence.local] fail` makes updates fail | Plays an ad's events without showing one, a poll apart: the placements `[ads.local.placements.<id>]` list, each a `format` (`banner`, `interstitial`, `rewarded`) with a `reward` and `amount`; `[ads.local] fill = false` finds no ads, `watch = "skip"` closes rewarded ads before their reward |

- **The runtime's `Presence` and `Ads`** are what games use, like the other four. A project that
  lists no module behaves as `null`.
- **Checked** by the `local` backends' tests, the runtime's, and the `stores` sample, which now
  also sets a status and loads, shows and is rewarded by a rewarded ad. Its checks run it with
  `local` and `null` on Windows, and it ran on the A52s and the Redmi.

## Consequences

- The six store interfaces are done; a game writes against `local`, and swaps in its stores'
  and its ad network's modules per platform in `dream.toml`. Next are the first store modules, in
  Toppler Valley.
- A paid build lists `ads = ["null"]` and has no ads, with no other change.
- An ad network's module shows its ads on top of the game's window, as AdMob's do on Android, and
  turns its callbacks into these events; it reads `set_personalized` when it loads.
- Discord isn't a store, but its activity is presence: a game can list it as a module of its own
  alongside a store's, if a game needs both, by a module that sends to each.
