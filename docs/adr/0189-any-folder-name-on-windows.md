# 0189. Windows gives programs their paths as UTF-8

- Status: Accepted
- Date: 2026-12-30

## Context

The engine keeps text as UTF-8 everywhere, and paths as `std::filesystem::path`. On Windows,
`path.string()` turns a path into the system's own code page, which has only some of the letters
there are: a computer set to Spanish has no Greek, Cyrillic or Japanese. A letter it lacks is an
error, and in an engine without exceptions ([ADR 0002](0002-cpp-subset.md)) that error ends the
program. So a game started from a folder named "ゲーム", or by a user whose name has such letters,
ended at once, before its first log line. Letters that the code page has came out as other bytes than
UTF-8, wrong in logs and reports.

## Decision

**Every program carries a manifest that sets its code page to UTF-8** (`cmake/utf8.manifest`).
`dream_configure_target` adds it to games, samples, tests and tools, and the cook tools that vcpkg
builds alone add it themselves. Paths, arguments, environment variables and Windows' functions that end
in `A` then all use UTF-8, as on every other system.

**A test starts a game from a folder with such a name** (`dream_hello_game_any_folder`).

The other way was to turn each path into text with a function of the engine's. There are dozens of
such places, new ones come with each feature, and a library that opens files by name would still get
it wrong.

## Consequences

- Games get it with a new build, and change nothing.
- Windows 10 reads the setting from version 1903 on (May 2019). Older ones ignore it, and do as before.
- A game's own module that reads text in the system's code page, such as an old file, has to ask for
  that code page by its number.
- A program not made with `dream_configure_target` needs the manifest too:
  `target_sources(<target> PRIVATE cmake/utf8.manifest)`.
