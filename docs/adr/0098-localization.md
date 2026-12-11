# 0098. Localization: translations, plurals and the system's language

- Status: Accepted
- Date: 2026-12-10

## Context

Play and the App Store list the languages a game supports, and players expect a game to start in
their phone's language. Games so far wrote their text in the code. Translators work with tools
such as Poedit, Weblate and Crowdin, which read and write gettext's `.po` files, and languages
differ in more than words: Polish has three plural forms, Arabic six, Japanese one, and French
counts 0 as singular. The roadmap's "Player-facing basics" step lists localization first, because
its settings menu and accessibility options need translated text.

## Decision

- **`localization::CatalogFormat`**, a module interface that only reads one language's file into
  a `Catalog`: each key's message, one form or one per plural form, and the language's plural
  rule, a function from a count to a form. Picking the language, falling back and filling in
  values stay in the runtime, the same for every format.
- **`po`** reads gettext's files, keyed by message id. It joins continued lines, undoes C escapes,
  and reads the header's `Plural-Forms` expression, C's operators on `n`, into a small evaluator,
  so any language gettext describes works without a table in the engine. As gettext does, it
  leaves out fuzzy entries and empty or partial translations, so the key falls back to the default
  language; it also leaves out entries with a `msgctxt`, since a game's keys are already unique.
  Without a header the rule is English's.
- **`null`** reads nothing, for games in one language: every key shows as itself.
- **`Platform::preferred_languages()`**, a new optional capability: the system's languages, most
  preferred first, as tags such as `pt-BR`. SDL's `SDL_GetPreferredLocales` gives them on
  Windows, Android, Linux and Apple platforms; it is empty where the platform can't tell.
- **The runtime's `Localization`** reads `[localization]` from `dream.toml`: `languages`,
  `default` (the first if unset), `folder` (`assets:/localization` by default) and
  `[localization.fonts]`, a font per language whose script the game's own font lacks. At start it
  chooses the first preferred language the game has, matching the tag, then the general language
  (`es` for `es-MX`), then another region of it (`pt-BR` for `pt-PT`), else the default.
  `set_language` switches, for a settings menu; the game keeps the choice in its own settings.
  `text(key, args)` fills `{name}` placeholders, with `{{` and `}}` for braces; `plural(key,
  count, args)` takes the form the language's rule gives and fills `{n}`. A key missing from the
  language falls back to the default language, then to the key itself, logged once, so a missing
  translation shows something rather than nothing.
- **The `localization` sample** has English, Spanish and Polish files, with a fuzzy entry and a
  message only English has, and prints its text in each, then in the system's language.

## Consequences

- Games keep keys in the code and text in files translators' tools already handle; adding a
  language is adding a file and a name in `languages`.
- Only the chosen language and the default are loaded, so memory doesn't grow with languages.
- UI documents still set text from code through `GameUi::set_text`; translating RML documents'
  text in place, and text running right to left, are left to the rest of "Player-facing basics".
  Fonts for other scripts are named per language, but loading them is the game's.
- Another format, such as Fluent, would be another module returning the same `Catalog`.
