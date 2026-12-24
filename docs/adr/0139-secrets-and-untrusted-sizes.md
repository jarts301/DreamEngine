# 0139. Secrets from the system's randomness, and sizes checked before a file is read

- Status: Accepted
- Date: 2026-12-21

## Context

A review of the engine's security found four things to make stronger:

- **Secrets.** The tokens that let a dropped player come back
  ([ADR 0128](0128-reconnecting.md)), the relay's room keys and codes
  ([ADR 0123](0123-relay.md)) and the tokens of direct connections
  ([ADR 0134](0134-direct-connections.md)) came from a generator meant for games' chance.
- **KTX2 textures.** The sizes and places a file's header claims weren't all checked against
  what the file holds.
- **glTF models.** The loader relies on cgltf's validation, which misses some counts.
- **Libraries with published vulnerabilities**: cgltf, miniaudio, dr_libs and brotli.

## Decision

- **A secret comes straight from the system's randomness**, `std::random_device`, for each number:
  never from a generator started from a seed. `ReconnectingTransport` and `RelayServer` no longer
  take a seed. On every platform the engine is built for, `std::random_device` reads the operating
  system's or the processor's secure source. `mt19937_64` stays where numbers aren't secret, such as
  the simulated network's losses.
- **Messages name a URL without its query, fragment, user name and password**, through `system_http`'s
  `shown_url`, since they end up in logs (added on 2026-12-24). Online services put a player's
  session, and a server its key, in the query.
- **The `ktx` module checks a file's header before libktx reads it**: at most 16384 pixels a side,
  one layer and face, no more levels than the size allows, each level inside the file, and none
  larger than RGBA8 would be. It then checks each level against the pixels libktx holds before
  copying it. Since 0.5.3, it also refuses a texture that takes more than 512 MB once decoded
  ([ADR 0142](0142-sanitizers-and-fuzzing.md)), as the reader of PNG and JPEG images does.
- **The model loader** refuses more than 2^32 of anything and a skin with too few matrices, after
  cgltf's own validation.
- **Four overlay ports** in `cmake/ports`, each of which says when to remove it:

  | Library | Change | Fixes |
  |---|---|---|
  | cgltf 1.15 | A patch, from cgltf's pull requests #293 and #296, not merged yet | CVE-2026-75148, CVE-2026-32845, CVE-2026-112019 |
  | miniaudio | 0.11.26 | CVE-2026-150624 |
  | dr_libs | The commit of 2026-11-26 | The same mistake as miniaudio's, and CVE-2026-32836 |
  | brotli | 1.2.1 | CVE-2026-111497, reached through WOFF2 fonts |

  Moving vcpkg's baseline instead would have changed every library at once.

Three published vulnerabilities are left, because the engine doesn't call the code they are in:
FreeType's CVE-2026-50811, in reading a variable font's current design (RmlUi only lists its
variations); zlib's CVE-2026-85091, in writing `.gz` files; and cgltf's CVE-2026-112018, for programs
that skip its validation. They go when the baseline moves.

## Consequences

- Nothing changes on the wire or in files: old and new versions of a game play together, and a host
  or relay is protected once it is updated.
- Tests give lying KTX2, glTF and WAV files, which must be refused. More of them, made by a fuzzer
  under sanitizers, are a later step.
- A texture larger than 16384 pixels a side is refused, which no graphics API here would take.
- Room codes stay five letters, so they are short enough to read aloud. They let a player ask to
  join; they aren't a password.
