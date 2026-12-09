# 0089. Orientation, and the iOS lifecycle on an iPhone

- Status: Accepted
- Date: 2026-12-09

## Context

Step 1 of Phase 14 ends iOS work with two things [ADR 0088](0088-ios-on-moltenvk.md) left out:
an orientation setting, and the app lifecycle Android has, checked on an iPhone.

- **Orientation.** Games turned with the phone, so Toppler, made for landscape, was shown in
  portrait when the phone was held upright. On iOS, which ways up an app may be shown is read from
  its `Info.plist` before it starts, and SDL also asks for them as the window is made. On Android
  SDL asks for them in the same way.
- **The lifecycle.** SDL reports going to the background and coming back, the surface going and
  coming back, and low memory, on iOS as on Android, through the events the runtime already handles
  (pausing, dropping the swapchain, the game's `on_low_memory`). None of it had been seen on an
  iPhone, and the runtime logged none of it, so a log didn't show it either.
- **The safe area.** Played on the iPhone in landscape, Toppler's menus dimmed the game in the
  safe area alone: interfaces are laid out there, so the camera cutout's side and the home
  indicator's strip stayed bright, which looked off.

## Decision

- **An `orientation` setting in `[app]`:** `"any"`, the default, turns with the device;
  `"landscape"` keeps to landscape either way; `"portrait"` to portrait. iPads keep upside-down
  portrait in "any" and "portrait", as iPadOS expects. The runtime passes it to the platform in
  `WindowSettings`, and the `sdl3` module sets SDL's orientation hint before making the window, on
  iOS and Android alike. Desktops ignore it.
- **The iOS package reads it too.** `dream_add_game` reads `orientation` from the configuration's
  `[app]` table when the build is configured, and `DreamIosPackage.cmake` lists those orientations
  in the `Info.plist`, so iOS starts the app the right way up. A value other than the three fails
  the configure, as the runtime refuses it at start.
- **Toppler and the game template choose landscape.**
- **Each lifecycle change is logged:** paused, resumed, the surface gone and back, and low memory,
  as a warning. They are rare, and they explain a player's log.
- **A document's own background reaches past the safe area.** `ui::FrameInfo` carries the
  `margins` between the safe area and the surface's edges. The `rmlui` module draws each shown
  document's background color over them, as four bands around the area, beneath everything else,
  so a menu dimming the game dims all of the screen, while its contents stay in the safe area.
  The `markup` module, frozen ([ADR 0022](0022-licenses-and-frozen-libraries.md)), leaves its
  backgrounds in the safe area.

## Consequences

- On the iPhone 11, Toppler stays in landscape when the phone turns, and the log shows it pausing
  and resuming across a lock and unlock; and pausing, losing its surface, getting it back and
  resuming across the Home screen and the app switcher, three times, with levels played afterwards.
  Its menus now dim the whole screen, by hand on the phone.
- Low memory wasn't sent: an iPhone can't be told to warn by hand, and this Mac has the
  Simulator's command-line tools but not its app, whose Device menu sends one. The runtime handles
  the event as it does on Android, where it has been checked.
- An RmlUi test checks the bands: none for a document without a background, and one reaching the
  surface's edge, drawn first, for a document with one.
- Android games get the setting too. Its activity's manifest still lists every orientation, and
  SDL restricts them as the window is made, so a landscape game may show in portrait for a moment
  as it starts, held upright, before turning.
