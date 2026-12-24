# 0152. Getting a player back on another device

- Status: Accepted
- Date: 2026-12-23

## Context

A player is the id their device made ([ADR 0119](0119-online-services.md)). It needs no account, so
people play at once, but whoever reinstalls the game or changes phones is a new player, without their
name, friends, rating, cards or coins ([ADR 0150](0150-player-data.md)). Google Play also asks that a
player who has an account can delete it, in the game and from a web page.

## Decision

People still play at once. Two optional ways get a player back on another device:

- **A recovery code**, such as `PNKG-355S-9JY3-7JAU`, which the player writes down. It needs no store,
  no email address and no fee. A new code cancels the one before.
- **A store account**, such as Google Play Games, linked once.

**`online_services` links and signs in**: `link_account`, `unlink_account`, `request_recovery_code`,
`sign_in_with`, `sign_in_with_code`, `request_accounts` and `delete_player`. They have defaults, so a
game's own module still builds, and answers Failed.

**`player_account` is a new interface**, which asks a store for a proof of who the player is. The engine
has `null` and `local`, a made-up account for tests. Google's, Apple's and Steam's need the store's
library and the game's own registration, so they are game modules ([ADR 0093](0093-game-module-folders.md)).

- **Players are never merged.** An account that already has another player answers `AccountInUse`, and
  the game asks which to play. Adding two players' coins or ratings together would let anyone double them.
- **Changing player leaves the one before as they were.** If they have no code or account they are lost,
  so the game warns first: `LinkedAccounts::recoverable()` says so.
- **The services keep only a code's SHA-256**, so a copy of the database holds no code. A code has 16
  letters and digits, too many to guess, and is shown once.
- **Deleting is at once and for good**: data, friends, ranking and name. A player's opponents keep the
  match in their history, under a made-up name. The history no longer stores names, so it shows each
  player's present one.
- **Made-up accounts work only where they are asked for**: `[online_services.nakama] test_accounts`.

In Nakama, accounts are its own links, checked with the store by Nakama. Codes are custom ids that
only the module makes: it refuses a client that tries to link or sign in with one directly.

## Consequences

- Existing players and games keep working unchanged. A game that uses this needs the new `dream.lua`
  on Nakama first.
- **Whoever has a code has the player.** A new code stops the old one, but a device that already signed
  in with it stays signed in.
- Linking a second account of the same store replaces the first.
- Most stores' proofs work once, so a game asks for a new one each time.
- A ban goes with a deleted player: someone banned can start again, as they could by reinstalling.
- Without the game's Google credentials, Nakama doesn't check which game a Google proof was made for.
  [Hosting](../guides/hosting.md#store-accounts) says how to give them.

## Not done

- Modules for the real stores, which come with the game that needs them.
- Signing in by email, which needs a service that sends mail.
- The web page to ask for a deletion, which is the game's. A server can do it with `dream_account_delete`.

## What was checked

- Tests of `local`, `nakama` and the runtime.
- `arcade_duo`'s `accounts` check, on `local` and through a running Nakama 3.43: three devices, where a
  second finds the player and their data by the account, a third by the code, and nobody once they are
  deleted.
- The module in that Nakama, with `tools/online/test_module.py`: wrong, cancelled and guessed codes, an
  account in use, two devices linking at once, and deletion.
- Nakama's own Google link and sign-in, against a stand-in for Google's servers. **Not checked: a real
  store account**, which needs a game registered with the store.
