# 0100. Translating UI documents

- Status: Accepted
- Date: 2026-12-11

## Context

[ADR 0098](0098-localization.md) gave games their text in the player's language through the
runtime's `Localization`, but a game's menus are RML documents, and their text was written in the
documents. Translating it meant giving each element an id and setting its text from code, again
whenever the player changed the language. RmlUi's own hook, `SystemInterface::TranslateString`,
runs only as a document is read, so changing the language would mean reloading every document,
losing focus, form values and what is shown. A language whose script the game's font lacks, such
as Japanese, also needs a font of its own: `[localization.fonts]` names it, but nothing loaded it.

## Decision

- **Documents mark their text with `data-text`**, as in
  `<button id="start" data-text="menu.start">Start</button>`. The element's contents become its
  key's message as plain text. The text written in the document is what shows where no
  translation is used, and it keeps documents readable.
- **`GameUi` gets three optional capabilities**, which do nothing by default:
  - `set_translator(function)` translates documents loaded from then on.
  - `translate_documents()` translates the ones loaded already, in place, so focus, values and
    visibility stay.
  - `load_fallback_font(path)` loads a font for characters the others lack.
- **The backends:**
  - **`rmlui`** walks each document's elements, and loads fallback fonts as RmlUi fallback faces,
    which RmlUi uses for any character whatever family a style sheet names.
  - **`markup`** does the same through a new `Context::translate`. It chooses fonts only by
    family, so a language's font there is one a style sheet names.
  - **`null`** keeps the defaults.
- **`UserInterface::use_localization(app, text)`** connects the two. It sets the translator,
  translates what is loaded, and loads the language's font, once each, before translating.
  - When `Localization::set_language` changes the language, it publishes a new event,
    `LanguageChanged`, on the App's bus. `UserInterface` then translates its documents again.
  - Without languages, as without a localization module, documents keep their own text rather
    than show their keys.
- Text the game sets itself, such as scores, or a label that changes with the game's state, goes
  through `Localization` in code; the game can follow `LanguageChanged` too. An element the game
  sets has no `data-text`, or translating again would overwrite it.
- **The `ui` sample** marks its documents' text, has English and Spanish files, sets its own
  labels through `Localization`, and its title's Language button switches between the two. Its
  checks list only English, so their picture doesn't depend on the machine's language.

## Consequences

- Translating a menu is adding attributes and lines in each language's file; no ids or code.
- Only text content is translated. Attributes, such as a text field's placeholder, aren't yet.
  Messages with placeholders or plurals are set from code, which has their values.
- Text running right to left still needs shaping in RmlUi, left to "Player-facing basics".
