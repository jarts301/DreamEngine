# 0094. Store services: achievements and billing

- Status: Accepted
- Date: 2026-12-10

## Context

[ADR 0083](0083-proprietary-sdks-in-game-modules.md) keeps stores' SDKs in games and gives the
engine the interfaces, one per kind of service, with `null` and `local` backends;
[ADR 0093](0093-game-module-folders.md) let games add the modules. This is the first two
interfaces: `achievements`, and `billing` for in-app purchases. They have the two shapes the
others share. Unlocking an achievement is a request whose answer rarely matters. A purchase opens
the store's own dialog and finishes seconds or minutes later, or never, when the player closes it.

## Decision

- **Requests start, results arrive as events.** Every request returns at once; the backend's
  `poll`, called once a frame, appends what finished since the last call. Stores answer on their
  own threads or callbacks, and a backend keeps their answers until `poll`, so a game sees them on
  its own thread, at a known point of the frame, as it reads input. No call waits.
- **`achievements::AchievementService`**: `request_list`, `unlock`, `set_progress` (0 to 1,
  never going back; 1 unlocks), answered with `Listed`, `Unlocked`, `Progressed` or `Failed`.
- **`billing::BillingService`**: `request_products` (titles and prices as the store shows them),
  `purchase`, `restore` (everything the player owns) and `consume` (for consumables, once
  granted), answered with `Products`, `Purchased`, `Cancelled`, `Failed`, `Restored` or
  `Consumed`. Products are consumable, permanent or a subscription. Granting is the game's job:
  it grants what `Purchased` names, then consumes a consumable, as Play Billing and StoreKit
  expect; a consumable not yet consumed is still owned, and restore lists it.
- **`available()`** says whether there is a service behind the backend, so a game can hide a
  shop or an achievements button. `null` has none.
- **Backends get the user folder through `start`.** `core::UserFiles` reads and writes text
  files relative to `user:/`; the runtime binds it to the virtual file system, tests to memory.
  Modules still get only the configuration when created, and nothing that touches files happens
  before the game starts them.
- **The engine's backends:**

  | Backend | Achievements | Billing |
  |---|---|---|
  | `null` | An empty list; unlocking and progress do nothing | Sells nothing; purchases fail; the player owns nothing |
  | `local` | Those `[achievements.local] ids` lists, kept in `user:/achievements_local.txt` | Those `[billing.local.products.<id>]` lists, free, kept in `user:/billing_local.txt`; `[billing.local] outcome` makes every purchase succeed, cancel or fail, to try each of the game's paths |

  `local` answers at the next `poll`, not inside the request, so a game written against it
  already handles results that come later, as a store's do.
- **The runtime's `Achievements` and `Billing`** are what games use, like `Audio`: `initialize`
  creates the project's module and starts it, `update` once a frame gathers the results into
  `events()`. A project that lists no module behaves as `null`, so a game builds on a platform
  where it has no store.
- **Checked** by the `local` backends' tests, the runtime's, and the `stores` sample, which lists
  the achievements, buys, grants and consumes coins, buys a permanent product or restores it on
  a later run, and unlocks achievements for it: its checks run it with `local` and `null` on
  Windows, and it ran on the A52s and the Redmi, twice each, the second run restoring. Toppler
  Valley lists its achievement and product with `local`, on Windows and the A52s.

## Consequences

- A game writes its achievements and purchases once, against `local`, and swaps in a store's
  module per platform in `dream.toml`, such as `billing = ["google_play", "local"]`.
- `leaderboards`, `cloud_saves`, `presence` and `ads` follow the same shape, the next part of this
  step.
- A store module turns its SDK's callbacks into these events. Purchases that arrive with no
  request, such as one finished after the game was closed or bought outside it, are reported as
  `Purchased` when the module sees them, so a game must grant whatever `Purchased` names, not only
  what it asked for.
- Validating purchases on a server, against fraud, is left to games that have one; the token is
  in `Purchase`.
