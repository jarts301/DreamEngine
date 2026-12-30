# 0181. How sound goes through a house

- Status: Accepted
- Date: 2026-12-29

## Context

`audio` places a sound in a straight line from the listener, as if there were no walls. In a house, a
player hears a monster in the next room as if it stood beside them, and can't tell where to go. Real
sound comes through the door, and is dull behind a wall.

## Decision

**An `acoustics` interface** takes rooms, the openings between them and where each sound is. For each
it says where it seems to come from, how loud, how muffled and with how much echo, and for the
listener's room how that echoes. It only decides. `runtime::Acoustics` tells the audio module, by the
effects of [ADR 0180](0180-sound-groups-effects-and-echo.md).

- `rooms` finds the shortest way from the sound to the listener through the openings. The sound comes
  from the last opening on it, as far away as the whole way is long. Each corner and each half closed
  door makes it quieter and duller. If it would be louder straight through the wall, or has no other
  way, it is heard through that, low and dull. In the same room, something in between muffles it a
  little.
- `null` leaves every sound as it is.

**Rooms are boxes in the scene**, `sound_room`, and doorways are `sound_opening`, which finds its two
rooms by itself. The game changes an opening's `open` as its door moves.

**It covers every sound heard from a place, without the game's doing.** `Audio` hands it each voice
from `play_at` and each `spatial` source. Sounds without a place, such as music, stay as they are.

## Alternatives

- **Only a ray to the listener.** A sound around a corner would be muffled, but still come from
  behind the wall, which leads the player the wrong way.
- **Many rays that bounce**, as Steam Audio has. It needs no rooms, but costs a lot on old PCs, and a
  designer can't tell a room to sound larger than it is.
- **The rooms of `room_visibility`** ([ADR 0172](0172-visibility.md)). What is seen
  and what is heard differ: a closed wooden door hides a room, but lets its sound through. Games
  without one of them would have to describe the other.

## Consequences

- Someone places a box for each room that should sound different. A level without any works too:
  sounds are only muffled by what stands in between.
- It costs one ray for each sound in the listener's own room, and no more.
- Enemies' hearing is `perception`'s ([ADR 0178](0178-perception.md)), and doesn't use the rooms yet.
