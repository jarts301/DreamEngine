# 0101. A settings menu template

- Status: Accepted
- Date: 2026-12-11

## Context

Every published game needs a settings menu, and the engine has had its parts for a while:
display modes and vsync ([ADR 0099](0099-display-modes.md)), bus volumes (ADR 0012), languages
([ADR 0098](0098-localization.md), [ADR 0100](0100-translating-ui-documents.md)) and rebinding
(ADR 0074). Each game would still write the same screen and the same code to show and change
them, and to keep the player's volumes and language between runs, which nothing kept.

## Decision

- **The runtime's `SettingsMenu`** drives a document by its element ids. It applies each change
  as the player makes it:
  - The display mode cycles Windowed, Borderless and Full screen. Full screen also has a
    resolution that steps through the screen's sizes, largest first.
  - A vsync checkbox.
  - Music, effects and interface volume sliders, each with its amount.
  - The language, which cycles through the project's languages and shows each by its name in
    itself.
  - An optional Controls button. The game answers it with its own controls screen.
  - Back, which hides the menu and publishes `SettingsMenuClosed`.
- **What the menu changes is given to it as `SettingsMenuParts`:** `Audio`, `Display` and
  `Localization`, each optional. The menu hides the rows of what it wasn't given or can't change,
  such as the display mode on phones.
- **It keeps the volumes and language** in `user:/settings/preferences.toml`, and applies them in
  `initialize` on the next run. `Display` already keeps its own file.
  - A file that doesn't read is ignored with a warning, and so is a language the game no longer
    has.
  - `[settings_menu] keep = false` neither reads nor keeps them, as screenshot checks need.
- **The engine ships the menu** in `runtime/assets/settings_menu`, as `assets:/dream/...` files:
  - its RML and RCSS;
  - Lato, under its open font license, which the menu loads itself. RmlUi shows no text in a
    family it hasn't loaded, and the engine can't know the game's fonts.
  - English and Spanish text.
  
  A game adds it with `ASSETS ... "${DREAM_SETTINGS_MENU_ASSETS}"`. To change the look, a game
  passes its own copy of the document, keeping the ids.
- **`Localization` reads the engine's text** from `assets:/dream/localization`, under the game's
  own: a game's file can give any key another message, or text in a language the engine lacks.
  `Localization::has` tells whether a key has text.
- **The rmlui backend's `set_value` ticks or clears a checkbox**, and `value` gives a checkbox's
  value only while it is ticked, as the markup backend already did and as Change events give it.
- **The new `settings_menu` sample** opens the menu from a title screen. Its checks show the menu
  in English without the display rows, so the picture is the same on desktops and phones.

## Consequences

- A game gets a translated, gamepad-ready settings menu from a few lines, with its choices kept.
- Quality presets, a frame cap and accessibility options aren't in it yet. They are more rows
  when the engine has them.
- Lato has Latin letters only. Language names in other scripts, such as "日本語", need the
  language's font in `[localization.fonts]`.
- `SettingsMenuParts` grows with each row added, so games set its fields by name.
