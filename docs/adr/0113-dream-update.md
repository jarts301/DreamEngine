# 0113. `dream update`: a game's vcpkg.json and find_package kept in step with its SDK

- Status: Accepted
- Date: 2026-12-15

## Context

`dream new` ([ADR 0045](0045-installable-sdk.md)) makes a game's `vcpkg.json` from the SDK's, and
its `find_package(DreamEngine <major>.<minor>)` from the SDK's version. Neither followed the SDK
afterwards. Moving Toppler Valley to the first SDK release, 0.3.0, took two hand edits found only by
failing builds: `find_package` still asked for 0.2, which a 0.3 SDK refuses, and `vcpkg.json` lacked
`sheenbidi`, which the engine's text had needed since ADR 0107. With an SDK from every merge
([ADR 0110](0110-sdk-releases-from-every-merge.md)), games move between SDKs often.

## Decision

`dream update [--path <folder>] [--check]`, run with the `dream` of the SDK the game moves to:

1. **`vcpkg.json` is made again from the SDK's**, as `dream new` makes it, now through yyjson,
   which the tool links, rather than text edits:
   - the SDK's fields in its order: its dependencies, overrides, features and `builtin-baseline`;
   - without the engine's test framework, `doctest`, unless the game lists it itself, and without
     the engine's `license`;
   - the game's `name`, version and other fields of its own, such as its license, kept;
   - the game's dependencies, overrides and features that the SDK doesn't list, kept after the
     SDK's, and reported, since some may be ones only an older engine needed.
2. **`find_package(DreamEngine x.y)` asks for the SDK's line.** A game that asks for a newer line
   than the SDK's is refused, rather than moved back.
3. **It reports** each change, such as the libraries it adds and a new baseline, and writes nothing
   when there is none. **`--check`** reports without writing and exits with 1 if anything would
   change, so a game's CI can tell it has fallen behind its SDK.

`dream new` goes through the same function, so a new game's `vcpkg.json` is the one `update` would
make.

## Consequences

- Moving a game to another SDK is one command, then a reconfigure.
- A library the engine stops needing stays in a game's `vcpkg.json` until removed by hand, since
  the tool can't tell it from one of the game's own; it says so each time.
- The game's `vcpkg.json` is written in yyjson's layout, two-space indented, which is the SDK's.
  A game whose file was laid out otherwise gets it rewritten once, reported as such.
- Other files `dream new` copied, such as `CMakePresets.json` and the release workflow, are not
  updated: they are the game's to change, and the engine's release notes say when they should be.
- The test `dream_update` (`cmake/tests/dream_update_test.cmake`) puts a new game behind its SDK and
  checks both modes, and that a newer line is refused.
