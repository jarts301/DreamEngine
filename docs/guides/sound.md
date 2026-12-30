# Sound: rooms, doors, echo and music

How to have a sound come through the right door, a hall echo, the world go dull under water, and
music follow the game. The [acoustics](../../samples/acoustics) sample has all of it. The design is
in ADRs [0180](../adr/0180-sound-groups-effects-and-echo.md), [0181](../adr/0181-acoustics.md) and
[0182](../adr/0182-layered-music.md).

Each part works without the others, and a game that lists none of it sounds as before.

## Setting up

```toml
[modules.windows]
audio = ["miniaudio", "null"]  # portaudio has no groups, effects or echo.
acoustics = ["rooms"]
music = ["layers"]

[audio.groups.world]           # As many as you like.
bus = "effects"                # The default. Or "music" or "interface".
volume = 1.0

# All optional, with what they are by default:
[acoustics.rooms]
wall = 0.12                    # How loud a sound is through a wall,
door = 0.25                    # through a closed door,
behind = 0.7                   # and behind something in the same room.
muffled = 450.0                # Through a wall, tones above this many hertz are lost.
```

```cpp
// on_start, before loading the scene:
if (auto ready = m_audio.initialize(app); !ready.has_value()) {
    return ready;
}
if (auto ready = m_acoustics.initialize(app, m_audio); !ready.has_value()) {
    return ready;
}
if (auto ready = m_music.initialize(app, m_audio); !ready.has_value()) {
    return ready;
}
m_acoustics.stop_at_walls(&m_physics, m_physics.layers({"level"}).value());

// on_update, last:
m_world->update_transforms();
m_music.update(seconds);
m_audio.update(m_world.get(), seconds);
```

`Acoustics` and `Music` must go before `Audio` does, so declare them after it.

## Rooms and doors

```toml
[entities.hall.transform]
position = [6.0, 1.5, 0.0]

[entities.hall.sound_room]
half_extents = [6.0, 1.5, 4.0]
echo = 0.7                     # How much it echoes, from 0 to 1.
seconds = 3.0                  # For how long.
softness = 0.2                 # From 0, as between tiles, to 1, as between curtains.

[entities.doorway.transform]
position = [0.0, 1.0, -2.0]

[entities.doorway.sound_opening]
half_extents = [0.15, 1.0, 0.5]
open = 1.0
```

- A room is a box, along the world's axes. Of two around the same place, the smaller one counts, so
  a closet can be inside of a hall. What is in no room is the open air, which doesn't echo.
- An opening joins the rooms at its two sides, through its shortest edge. Without one, rooms are heard
  only through the wall.
- Set `open` as the door moves, and what is behind it grows dull:

```cpp
registry.get<runtime::SoundOpening>(doorway).open = how_far_open;
```

- Leave the opening in the doorway. Don't put it on the door, which moves away.

| | How it echoes, to start from |
|---|---|
| Bedroom, with a carpet and curtains | `echo = 0.1`, `seconds = 0.3`, `softness = 0.9` |
| Corridor | `echo = 0.35`, `seconds = 0.9`, `softness = 0.4` |
| Bathroom | `echo = 0.5`, `seconds = 1.0`, `softness = 0.1` |
| Church or factory hall | `echo = 0.7`, `seconds = 4.0`, `softness = 0.3` |

It works for every sound that has a place, played with `play_at` or by a `spatial` `audio_source`.
`Audio::move` moves one from `play_at`. Music and the interface stay as they are.

**Put the `audio_listener` on the character's head**, with an entity whose parent is the character,
rather than on a camera behind it, which may be in another room.

`Acoustics::debug_draw` shows the rooms in blue, the openings from green to red as they close, and a
yellow line to where each sound is heard from. F does that in the sample.

## Groups

```toml
[entities.radio.audio_source]
sound = "assets:/sounds/radio.flac"
group = "world"
loop = true
spatial = true
```

```cpp
const audio::GroupHandle world = m_audio.group("world");
m_audio.play_at(sound, position, {.group = world});
m_audio.pause_group(world, true);                                     // While a menu is open.
m_audio.fade_group(world, 0.2f, 1.5f);                                // While someone speaks.
m_audio.set_group_effect(world, {.volume = 0.7f, .low_pass = 350.0f}); // Under water.
m_audio.set_group_effect(world, {});                                  // And out of it.
```

## Music that follows the game

A score is a file such as `assets/music/house.music.toml`:

```toml
[values]
tension = 0.0                  # What the game sets, and what it is at first.

[pieces.explore]
tempo = 90.0                   # Beats per minute.
beats = 4                      # In a bar.
bars = 16                      # How long it is. Needed for changes = "end" and without a loop.
changes = "bar"                # When another may take its place: "now", "beat", "bar" or "end".
fade = 2.0                     # Seconds in which it fades once another begins.

[pieces.explore.layers.base]
sound = "assets:/music/explore_base.flac"

[pieces.explore.layers.drums]
sound = "assets:/music/explore_drums.flac"
volume = 0.8
by = "tension"                 # Silent while it is at `from` or less, and full from `to` on.
from = 0.3
to = 0.7
fade = 1.0                     # Seconds in which it follows.

[pieces.found]
tempo = 90.0
bars = 1
loop = false                   # Once, and then `next`.
next = "chase"

[pieces.found.layers.all]
sound = "assets:/music/found.flac"

[pieces.chase]
tempo = 140.0

[pieces.chase.layers.all]
sound = "assets:/music/chase.flac"
```

```cpp
m_music.play("assets:/music/house.music.toml", "explore");
m_music.set("tension", how_sure_the_enemies_are);  // Each frame, if you like.
m_music.play("assets:/music/house.music.toml", "found");
m_music.stop(3.0f);
```

`play` may be called each frame: the piece that plays goes on. Read a score early with `load`, such
as while the title is shown, as its sounds are read with it. A `from` above `to` makes a layer that
is silent once the value is high.

## What to ask a musician and a sound designer for

The engine reads WAV, FLAC and MP3. FLAC is best: it is as good as WAV and half as large. Don't use
MP3 for what loops, as it adds a short silence.

| What | Format | Length |
|---|---|---|
| Music, a file for each layer | FLAC, stereo, 48 kHz | All layers of a piece exactly as long as each other, a whole number of bars, 1 to 3 minutes, and made to loop |
| Pieces that play once, such as for being found | FLAC, stereo, 48 kHz | A whole number of bars, 1 to 8 seconds |
| Air of a room or outdoors, such as wind or a fridge | FLAC, 48 kHz. Stereo if it is all around, mono if it has a place | 30 to 60 seconds, made to loop |
| Steps, for each kind of floor | WAV or FLAC, mono, 48 kHz | 0.2 to 0.5 seconds, 4 to 6 of each |
| Doors, locks and things to use | WAV or FLAC, mono, 48 kHz | 0.5 to 3 seconds |
| Voices and noises of enemies | WAV or FLAC, mono, 48 kHz | 0.5 to 4 seconds, 3 or more of each |

**What has a place must be mono and dry**, recorded without a room around it: the engine adds the
echo. Tell the musician the tempo and the beats in a bar, as the score needs them.

## What isn't there yet

- Echoes recorded in real places.
- Sounds that change with a value, such as a motor's.
- Enemies that hear through these rooms: they hear by how far a noise is and by walls
  ([Enemies](enemies.md#seeing-and-hearing)).
