# 0182. Music in layers

- Status: Accepted
- Date: 2026-12-29

## Context

Music in a tense game follows what happens: drums join while something hunts the player, and the piece
for a fight begins on a beat, not in the middle of a note. With `audio` alone, each game would have to
write that.

## Decision

**A `music` interface** reads a score, a text whose form is the module's own, takes the values that the
game sets, such as `tension`, and tells a player which layers to start, fade and stop, and when.
`runtime::Music` is that player, and plays them on the music bus through `runtime::Audio`.

- `layers` has pieces, each of sounds of the same length that play at once. A layer is as loud as one of
  the values has it. A piece says when another may take its place: at once, or on its next beat, bar or
  end. One without a loop is followed by the next.
- `null` plays nothing.

**It goes by the output's clock**, not by the game's frames, and is told of a change a quarter of a
second ahead. So layers start on the same sample and stay together, also in a slow frame.

**All layers of a piece play the whole time**, the silent ones too. One that comes in is at the right
place at once.

## Alternatives

- **FMOD or Wwise.** They have tools for composers, but are proprietary: a game can have either in a
  module of its own ([ADR 0083](0083-proprietary-sdks-in-game-modules.md)), behind this interface.
- **Starting layers as they are needed.** They would have to begin in the middle of the file, which not
  every format can do exactly.

## Consequences

- A score's files are kept in memory together. Longer ones are decoded while they play.
- An audio module without `timing`, such as `portaudio`, starts layers with the frame, so they are a
  little apart, and doesn't fade them.
- Layers are best as FLAC or WAV: MP3 adds a short silence that is heard in a loop.
