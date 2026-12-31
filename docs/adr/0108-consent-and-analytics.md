# 0108. The player's consent, and analytics

- Status: Accepted
- Date: 2026-12-12

## Context

Three things in the engine can send data about players. Crash uploads
([ADR 0043](0043-crash-uploads-and-texture-cookers.md)) describe their device, and left asking
them to the game. Ads ([ADR 0096](0096-presence-and-ads.md)) wait for a game to say the player
consented. Analytics, events about how a game is played, didn't exist. Laws such as the EU's GDPR
ask for the player's agreement first. Apple and Google also have forms of their own: App Tracking
Transparency's prompt, and the User Messaging Platform for ads.

## Decision

### Consent

- **The runtime's `Consent` holds the player's answer for each of three purposes**: analytics,
  crash reports and personalized ads. It keeps them in `user:/settings/consent.toml`, and publishes
  `ConsentChanged` when one changes. Analytics, crash uploads and `Ads::use_consent` follow it.
- **Nothing is sent until the player agrees.** A project can set a purpose to `"opt_out"` in
  `[consent]`, which allows it until they refuse. That is the project's decision to make, where the
  law lets it. While the kept answers can't be read, nothing is allowed, as they may be refusals.
- **The game asks**, on a screen of its own: `needs_asking` says whether there is anything to ask,
  and `set` keeps an answer. The settings menu shows a checkbox for each purpose the game lists a
  module for, so players can change their mind.
- **The `consent` interface is for forms that aren't the game's.** A module says which purposes it
  covers, and those are answered by its form alone: `set` shows the form instead. `null` covers
  nothing. `local` plays a form's answers. Apple's prompt and Google's form will be modules in
  games, as store modules are ([ADR 0083](0083-proprietary-sdks-in-game-modules.md)).
- **Crash uploads read the kept answer before `Game::on_start`**, at the new `AppStarting` event,
  so a game that crashes while starting still reports it. They start as soon as the player agrees,
  and stop after the report under way when they no longer do.

### Analytics

- **The `analytics` interface is shaped like `crash_upload`**: a module turns a batch of events into
  requests, and the runtime sends them through `Platform::post_http`. No SDK is linked.

  | Backend | Does |
  |---|---|
  | `null` | Nothing; no events are gathered |
  | `local_log` | Writes each event to the game's log, and sends nothing |
  | `posthog` | Sends batches to PostHog, open source, in its cloud or on one's own server |

- **The runtime's `Analytics`** gathers events only while the player allows it, and sends them every
  30 seconds, at 50 events, when the game goes to the background and when it ends. Without a
  network the newest 1,000 wait. They are kept in memory only.
- **Players are told apart by a random id**, made when they agree and forgotten when they refuse,
  with whatever wasn't sent. `posthog` asks for no person profile, and for no location from the
  player's address unless `location = true`.
- **The engine records nothing by itself.** What to record is the game's choice.

### Requests from Macs and iPhones

`sdl3` gives `post_http` there with `NSURLSession`, as it uses WinHTTP on Windows and Java on
Android. The system's `User-Agent` and `Accept-Language`, which tell its version and the player's
languages, are replaced.

## Consequences

- **A game that uploads crash reports today stops until its players agree.** To keep the old
  behavior it sets `crash_reports = "opt_out"` in `[consent]`.
- The engine ships no first-run question, only the settings menu's rows. A game that wants answers
  shows a screen of its own.
- Events not sent when the game ends without a network are lost.
- PostHog still sees the address requests come from, as any server does, and keeps it unless the
  project's settings there discard it.
- Macs and iPhones can now send crash reports too. A report was uploaded from a Mac program run from
  its build folder; packaged Mac apps and iPhones are still to be checked.
- Checked on a Mac against a local server standing in for PostHog and Sentry, not against the real
  services. Windows, Linux and Android weren't built.
- Linux has no `post_http` yet, so nothing is sent from there.
- Still to come: the privacy manifest Apple asks for, listing what a game's modules collect.
