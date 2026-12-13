# 0107. Text running right to left, and displays on Macs and iPhones

- Status: Accepted
- Date: 2026-12-12

## Context

Three parts of the roadmap's "Player-facing basics" were left.

- **Text running right to left.** Games can be translated ([ADR 0098](0098-localization.md),
  [0100](0100-translating-ui-documents.md)), but RmlUi draws a line's characters from left to
  right in the order they are stored. Hebrew came out backwards, and Arabic backwards with its
  letters apart, where they join their neighbors.
- **The Mac's own full screen and vsync.** [ADR 0099](0099-display-modes.md) left Metal's vsync
  until a Mac could check it. A Mac's windows also have a green button, which takes the game to
  full screen without the game asking, so its settings menu and saved choice no longer matched
  the window.
- **Frame pacing on ProMotion displays**, which refresh up to 120 times a second and can vary it.

## Decision

### Text running right to left

- **`rmlui` gives RmlUi's font engine each line as it is shown.** A `FontEngineInterface` of ours
  wraps RmlUi's own, and reorders a line just before it is measured or drawn. Documents, wrapping
  and `set_text` keep the text as it is stored. Lines without such characters skip all of it.
  - The order is the Unicode bidirectional algorithm's, from **SheenBidi** (Apache 2.0), which
    also mirrors brackets. FriBidi, the usual choice, is LGPL, which
    [ADR 0022](0022-licenses-and-frozen-libraries.md) leaves out.
  - Arabic letters, with Persian's and Urdu's, become Unicode's presentation forms: the shape each
    takes between its neighbors, and lam and alef as one.
- **`GameUi::set_right_to_left`**, a new optional capability, says the documents' language is
  written so. Lines then run right to left where their characters don't say, such as the
  punctuation at their end, and each document's body gets the class `dream_rtl`, for style sheets
  to align text and mirror rows. `UserInterface::use_localization` calls it as the language
  changes, from the new `Localization::is_right_to_left`, which goes by the language's tag.
- **The engine's settings menu and subtitles** mirror their rows under that class.

HarfBuzz was the alternative. It shapes any script and places vowel marks exactly, but it gives
glyphs, not characters, and RmlUi's font engine only draws characters. It would mean a font engine
of our own, with its glyph atlases, fallback faces and effects. It can replace this one behind the
same interface if a game needs a script that has no presentation forms.

### Displays

- **`metal` has vsync**, through `CAMetalLayer.displaySyncEnabled` on Macs. iPhones have no such
  setting and always wait, so there it reports that vsync can't be turned off.
- **`platform::DisplayModeChanged`**, a new event, says the window entered or left full screen,
  and **`Platform::display_mode()`** says its mode now. `sdl3` gives both on desktops. The Mac's
  own full screen, a space of its own, is `Borderless`, which is also what choosing Borderless
  gives on a Mac.
- **`Display` takes such a change as the player's choice**: it follows and saves it, and an open
  settings menu shows it. A game's own changes send events on their way too, so `Display` asks for
  the mode instead of trusting the event.
- **iPhone packages declare `CADisableMinimumFrameDurationOnPhone`**, without which iOS holds
  games to 60 frames a second on ProMotion iPhones. A game saves battery with a frame limit
  ([ADR 0105](0105-graphics-quality.md)).
- **Frames are still presented as soon as the screen takes them.** Presenting with
  `afterMinimumDuration` was tried for frame limits and not kept. On an M1 Pro, measured by when
  frames reached the screen, a limit of 30 gave frames 33 ms apart with the limiter's sleep, but
  33 and 50 ms apart with the minimum duration added. A limit of 40 fell to 30.

## Consequences

- A game adds Arabic, Hebrew, Persian or Urdu as any other language: a file, a name in
  `languages`, and a font in `[localization.fonts]`. The font needs Unicode's Arabic presentation
  forms, which many Arabic fonts have but not all. Its style sheets add rules under `.dream_rtl`.
- The order is each line's, within one element's text. Several elements on a line, such as a bold
  word inside a sentence, stay in the order of the document.
- Typing such text in a text field isn't supported yet: RmlUi places the caret and the selection as
  if it ran left to right.
- Vowel marks are drawn where the font puts them by default. Letters without presentation forms,
  such as some of Sorani Kurdish's, are shown apart.
- `markup`, frozen by ADR 0022, ignores the direction and keeps drawing from left to right.
- Checked on an M1 Pro MacBook Pro in Low Power Mode: 60 frames a second with vsync and over 200
  without, and the green button and "Exit Full Screen" both followed and saved. The settings menu
  was drawn in Arabic and Hebrew with a system font.
- The rate above 60 on a ProMotion iPhone is not checked: the engine's iPhone 11 refreshes at 60.
