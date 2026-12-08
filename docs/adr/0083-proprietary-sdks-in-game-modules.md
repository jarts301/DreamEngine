# 0083. Proprietary SDKs in the games' own modules

- Status: Accepted
- Date: 2026-12-07

## Context

Games published on stores use those stores' SDKs: Steamworks for achievements, cloud saves and the
overlay; Google Play Billing and Play Games Services; StoreKit and Game Center; and, later, the
console vendors' SDKs. None of them is permissively licensed, so under
[ADR 0022](0022-licenses-and-frozen-libraries.md) none can be a dependency of the engine, and
console agreements usually forbid publishing even the code that calls their APIs.

The roadmap left this as an open decision between two places for the engine's own store modules:
a private repository beside the engine, or an optional folder in it, with an exception to ADR 0022.
Both make the engine the owner of every store integration, and either keeps a second repository in
step with the engine's interfaces or bends the license rule.

There is a third place: the games. Each game, or a studio's shared repository, already has the
developer agreements, the SDK downloads and the keys, and is private.

Today a game can't add a module. `dream_add_game` finds a backend only in the engine's
`modules/<interface>/<backend>` folder ([ADR 0006](0006-module-system.md)); texture cookers are the
one exception, with project folders in `DREAM_TEXTURE_COOKER_DIRS` (ADR 0043).

## Decision

- **Proprietary SDKs live only in games.** The engine never contains, downloads or calls one. It
  defines the interfaces, and ships `null` and `local` backends of each; a game, or a studio's
  repository the game uses, implements the store backends as ordinary modules.
- **Games add module folders.** A game names folders laid out as the engine's,
  `<folder>/<interface>/<backend>/CMakeLists.txt`, with `dream_add_module`, and `dream_add_game`
  looks in them before the engine's own `modules/` folder. A game's backend is chosen from its
  `dream.toml` like any other, per platform:

  ```toml
  [modules.android]
  billing = ["google_play", "local"]
  achievements = ["google_play", "local"]

  [modules.windows]
  achievements = ["steam", "local"]
  ```

  A backend with the name of an engine's backend for the same interface is an error, not an
  override, so a configuration always means one thing.
- **A studio shares integrations by sharing the folder**: a private repository of game modules,
  added to each game as a submodule or a path, is option C of the design discussion, and needs
  nothing more from the engine.
- **One interface per kind of service**, so a game can mix stores and services, and a platform
  without one leaves it `null`:

  | Interface | Job |
  |---|---|
  | `achievements` | Unlocking, progress, and the list with its state |
  | `leaderboards` | Submitting scores, reading ranges around the player and among friends |
  | `billing` | Products, purchases, restoring them, and consuming the consumable ones |
  | `cloud_saves` | The store's copy of a game's saves, beside `save_storage`'s local ones |
  | `presence` | What the player is doing, shown to friends |
  | `ads` | Banners, interstitials and rewarded ads, after consent |

  Accounts, friends, lobbies and matchmaking stay with Phase 16's `online_services`.
- **Results arrive as events.** Purchases, sign-in, uploads and reads finish later, often after a
  platform's dialog. Each interface starts requests and reports their results as events the game
  reads once a frame, as input does; no call blocks.
- **Game modules declare what their SDK needs.** What engine modules already declare stays the
  same for game modules: Java or Kotlin code in `android/java`, and `ANDROID_PERMISSIONS`. Added
  for them: Gradle dependencies, such as Play Billing's Maven artifact, and manifest entries,
  such as Play Games' application ID; later, iOS frameworks and Info.plist keys.
- **Tested in a private game.** Toppler Valley, a game in a private repository of its own made
  from `dream new`, carries the first store modules and is how the mechanism is checked; the
  engine's own tests use the `local` backends.

## Consequences

- The engine stays fully open source and follows ADR 0022 without exceptions.
- No second repository has to follow the engine: a change to an interface breaks the games that
  implement it, which their own builds show, as with any engine change they use.
- Each game, or studio, writes the integrations it needs; the engine documents each interface
  well enough, with its `local` backend as an example, to make that short work.
- Public CI can't build store modules, which is right: they don't exist in the engine.
- Consoles use the same mechanism: their platform, graphics and store modules are game modules,
  in private folders under each vendor's agreement.
- The roadmap's Steam, Google Play and Apple store work becomes interfaces, `local` backends and
  the game-module mechanism in the engine, and modules written in Toppler Valley to prove them.
