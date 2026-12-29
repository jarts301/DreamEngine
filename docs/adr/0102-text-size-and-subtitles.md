# 0102. Text size and subtitles

- Status: Accepted
- Date: 2026-12-12

## Context

Many players need larger text than a game was drawn with, and deaf players, or anyone with the
sound off, need to read what is said. Stores and console makers ask about both. The engine had
neither, and its settings menu ([ADR 0101](0101-settings-menu.md)) had no rows for them.

Scaling the whole interface is the easy way to larger text, as documents already follow the
screen's density. It doesn't work on phones: a panel that fits a phone held upright leaves the
screen when everything in it grows by half.

## Decision

- **Text size multiplies each document's own font size,** its body's. Text that inherits it or is
  sized in em grows, with boxes sized in em, while sizes in dp and pixels stay. So a panel keeps
  its width and its text wraps.
  - `GameUi::set_text_scale` is an optional capability, which both the `rmlui` and `markup`
    backends have. It applies at once, and to documents loaded later.
  - `UserInterface::set_text_scale` is the game's call, from 0.5 to 3.
  - A game's documents have to be made for it: the body sized in dp, everything else in em, boxes
    without fixed heights, and scrolling for what may not fit. A document whose text is all in dp
    looks the same at any size.
- **What doesn't fit scrolls.** `overflow: auto` with a `max-height` now works in both backends,
  with the wheel, by dragging as a finger does, and by moving the focus in RmlUi.
  - A press that drags more than 8 dp scrolls, and clicks nothing when let go. Sliders keep their
    own drags.
  - `markup` gained `overflow`, `max-height` and `pointer-events`.
  - RmlUi clips what a transformed element scrolls with a mask, which the engine's draw list
    doesn't have. The backend uses the rectangle around the mask, which is exact for the
    translations menus are centered with. Rounded corners don't cut what scrolls under them.
- **The runtime's `Subtitles`** shows what the game says, over a document the engine ships,
  `assets:/dream/subtitles.rml`.
  - The game calls `show(text, {.speaker, .seconds})` as it plays a voice or instead of one. A
    line without a time stays long enough to read it: 15 characters a second and one second
    more, from 1.5 to 8.
  - Up to three lines show, the newest lowest. They are white on a dark box, with the speaker's
    name in another color.
  - They have three sizes of their own, which the text size multiplies.
  - They are on for a first run, unless `[subtitles] enabled = false`. While off, lines still come
    and go, so turning them on shows what is being said.
  - The document lets the pointer through, and it is shown once, at the start: showing a document
    brings it to the front and takes the focus.
- **The settings menu has rows for both,** through two more `SettingsMenuParts`:
  - `text_size` offers 100, 125, 150 and 200%. The game turns it on, as only the game knows
    whether its documents are made for it.
  - `subtitles` gives a checkbox and their size.
  - `preferences.toml` keeps them in an `[accessibility]` table.
  - The menu follows the text size itself: above 100%, names go above their controls.
  - *Since added:* the row stays under the finger that pressed it, so pressing the same place again
    gives the next size. Rows above it grow with the text, which moved it away and put another
    setting there. The menu calls `GameUi::hold_in_place`, a new optional capability, before it
    changes the size. `rmlui` then scrolls the panel as the row moves. Where the panel has no more
    to scroll, it moves the panel, then shortens it, until the menu is opened again. The row's name
    changes the size too, as it and the button trade places. `markup`, frozen, doesn't hold it.
- **`UserInterface::load_engine_fonts`** loads the engine's Lato once, for both documents.
- **The new `accessibility` sample** has a conversation in subtitles and the menu's new rows. Its
  checks show the title screen at 150% with three subtitles.

## Consequences

- A game gets subtitles from three calls and its players can size them.
- The settings menu's document changed. A game with its own copy needs the new rows' ids to offer
  them, and works without them.
- The subtitles' text comes translated from the game, usually through `Localization`. Lato has
  Latin letters only, as for the menu.
- The two sizes multiply, so large subtitles at 200% fill much of a phone held upright, and long
  lines may push the oldest off its top. The newest is always in view.
- Subtitles don't follow voices by themselves, as the engine has no notion of a voice line. Audio
  captions with a direction, for sounds around the player, aren't there either.
- Color-blind modes come next. They are a filter on the finished picture, which the renderers
  apply rather than the interface.
