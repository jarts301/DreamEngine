# 0095. Store services: leaderboards and cloud saves

- Status: Accepted
- Date: 2026-12-10

## Context

[ADR 0094](0094-store-services.md) gave the first two store interfaces, `achievements` and
`billing`, their shape: requests start, results arrive as events at a once-a-frame `poll`, and
backends get the user folder through `start`. This adds the next two. Leaderboards are Steam's,
Play Games' and Game Center's; each keeps one best score per player and board, and gives the top
of a board or the entries around the player. Cloud saves are Steam Cloud, Play Games' saved games
and iCloud; a player's devices share them, so two devices can each save over a version the other
never saw.

## Decision

- **`leaderboards::LeaderboardService`**: `submit(board, score)`, answered with `Submitted` and the
  player's best there, which is the new score only if it beat the old; and
  `request_scores(board, range, count)`, with `Range::Top` or `Range::AroundPlayer`, answered with
  `Scores`: the entries best first, ranked from 1, and the player's own if they have one. Whether a
  board ranks high or low scores first, as for times, is the board's setting, in the store's
  dashboard or the configuration; the game only submits. Friends' boards are left for when a
  store's module needs them.
- **`cloud_saves::CloudSaveService`**: named slots of bytes the game writes as it likes, with a
  description to show the player. `request_list`, `load`, `save`, `remove`, answered with
  `Listed`, `Loaded`, `Missing`, `Saved` and `Removed`. Saving over a version this device hasn't
  loaded or saved is a `Conflict`, carrying the cloud's copy; the game shows the player both and
  calls `resolve(slot, Keep::Mine)` to save its own over it, or `Keep::Theirs` to load the cloud's.
  That is Play Games' model, and covers Steam's and iCloud's: the store's module turns what it
  learns of other devices' saves into the conflict. Slot names are letters, digits, `_` and `-`,
  so they make safe file names.
- **The engine's backends:**

  | Backend | Leaderboards | Cloud saves |
  |---|---|---|
  | `null` | Empty boards; submitting does nothing | No slots; loading finds none, saving fails |
  | `local` | The boards `[leaderboards.local.boards.<id>]` lists, each `order = "highest"` or `"lowest"`, with others' scores as `others = ["Ana 500"]`; the player's best kept in `user:/leaderboards_local.txt` | The user folder plays the cloud: a slot's data in a file per version, an index of the slots, and per device the versions it saw; `[cloud_saves.local] device` names the device, so two runs or two services with different names try conflicts on one computer |

  As in ADR 0094, `local` answers at the next `poll`. Equal scores rank in the order they got
  there, so the configuration's others come before the player. `local` cloud saves write a slot's
  data before the index that points at it, so a failed save leaves the cloud as it was.
- **The runtime's `Leaderboards` and `CloudSaves`** are what games use, like `Achievements`. A
  project that lists no module behaves as `null`.
- **A game keeps its saves in its user folder too.** The cloud is a way to share them, not their
  only home: without one, a game loses nothing. Versioned saves with migration and protection from
  corruption are step 4's `save_storage`, which will use `cloud_saves` underneath.
- **Checked** by the `local` backends' tests, two devices over one folder among them, the
  runtime's, and the `stores` sample, which now also submits a score, lists the board, loads its
  progress from the cloud and saves it, keeping its own copy on a conflict. Its checks run it with
  `local` and `null` on Windows, and it ran on the A52s and the Redmi, three times each, the later
  runs loading the earlier's save before saving over it.

## Consequences

- A game writes its leaderboards and cloud saves once, against `local`, conflicts included, and
  swaps in a store's module per platform in `dream.toml`.
- `presence` and `ads` are the rest of this step.
- A store module gets its board's order and its own entries' names from the store; `local`'s
  `player` and `others` are for trying a board before there is one.
- Saved data goes through `std::string`, so a game passes any bytes; stores limit the size, as Play
  Games does to 3 MiB a slot, and a store's module fails a save over its limit.
