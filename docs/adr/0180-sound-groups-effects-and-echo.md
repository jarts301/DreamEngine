# 0180. Groups, effects and echo in audio

- Status: Accepted
- Date: 2026-12-29

## Context

`audio` plays sounds at a volume, a pitch and a place, through one of three buses. A game that lives
from its sound needs more: a radio muffled behind a door, a hall that echoes, the whole world dull
under water, silent while a menu is open, and music whose parts start on the same sample.

## Decision

**`AudioDevice` gets more functions, all of which a module may lack.** Each has a default that does
nothing, or the nearest that the module can, and `features()` says what it has. So `portaudio`, with
the frozen `mixer` ([ADR 0022](0022-licenses-and-frozen-libraries.md)), and modules in games stay as
they are, and games run on them without the new sounds.

- **An effect for a voice**: a volume on top of its own, a tone above which it is muffled, and how
  much of it echoes. It changes over some hundredths of a second, as a jump is heard as a click.
- **One echo**, for the place that the listener is in: how long it lasts, and how dull it is.
- **Groups**, which a project names in its settings: voices that are faded, muffled and paused
  together. What they have echo goes with them.
- **Fades, and starting and stopping at a time** of the output's own clock.

**`miniaudio` does it with two nodes of its own.** The echo is Schroeder's method with the lengths of
Freeverb, both free for anyone to use. A voice gets the node for effects with its first effect, so
sounds without one are mixed as before.

`null` makes groups, so that games run the same.

## Alternatives

- **An `effects` interface of its own.** It would have to reach into the mixing that `audio` does.
- **Steam Audio or FMOD.** The first is large, and works out echoes from the level's shape, which the
  oldest PCs we support have no time for. The second is proprietary: a game can use it in a module of
  its own ([ADR 0083](0083-proprietary-sdks-in-game-modules.md)).
- **Echoes recorded in real places** (convolution). They sound better, but cost far more and need
  recordings. The interface has room for them later.

## Consequences

- Two voices that go through different rooms share one echo, that of the listener.
- With `portaudio`, sounds aren't muffled and don't echo, and groups do nothing.
- A game on PC should list `miniaudio` first.
