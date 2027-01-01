# Cinematics

Scenes that play by themselves: the camera cuts from one person to the other, they walk, talk and turn, and a lamp comes on
at the right moment. A file says what happens when.

`samples/cinematics` has one to play, skip and change.

## Turning it on

```toml
[modules.windows]
cinematics = ["timeline", "null"]
```

```cpp
// on_start, after the animation, the audio and the conversation that it uses. Leave out what you don't have.
m_cinematics.initialize(app, {.audio = &m_audio, .conversation = &m_talk, .physics = &m_physics});

// The player comes in.
m_cinematics.play("assets:/cinematics/meeting.cine.toml");

// on_update, after the physics and the camera have moved things, and before the animation.
m_cinematics.update(*m_world, seconds);
m_animation.update(*m_world, seconds);
m_world->update_transforms();
```

While `is_playing()`, leave out the player's own input. The code for your camera can go on as always: the cinematic
borrows the camera, and gives it back. That camera mustn't have a parent.

Read one behind a loading screen with `load(path)`, so that it begins without a wait.

## The file

Times are in seconds from the start, and distances in meters. Each thing is a table with a name of your own, and `at` says when it
begins. People and things are called as in the scene: `keeper` is `[entities.keeper]`.

```toml
length = 12.0     # Or else until the last thing in it has happened.
return = 1.5      # The camera goes back to the game's in the last 1.5 seconds. Without it, it cuts.
```

### What changes over time

`times` are moments since the table's own `at`, and each list has a value for each of them. One value alone counts for all.

```toml
[shots.door]
at = 2.0
times = [0, 3]
positions = [0, 1.6, 5,     # Three numbers for each moment, here at 2 s
             0, 1.6, 3]     # and at 5 s.
targets = [0, 1, 0]
```

`ease` is how it goes from one to the next: `"smooth"`, the default, starts and stops gently; `"linear"` keeps its speed, as
for someone who walks; `"step"` jumps.

### The camera

A shot lasts until the next one begins.

| Setting | What it does |
|---|---|
| `positions`, `targets` | Where the camera is, and what it looks at |
| `follow` | Positions count from this entity, and the camera goes along with it |
| `look_at` | Targets count from this entity: with `targets = [0, 1.4, 0]`, its face. Without `targets`, its feet |
| `fov` | How much it sees, in degrees from top to bottom. 45 by default; 25 is close, 70 wide |
| `roll` | Leans to the right, in degrees |
| `blend` | Seconds in which it comes from the shot before, or from the game's camera for the first. Without it, it cuts |

Over a shoulder:

```toml
[shots.over_the_shoulder]
at = 4.5
follow = "visitor"
positions = [-0.75, 1.75, 0.6]
look_at = "keeper"
targets = [0, 1.4, 0]
fov = 38
```

`follow` doesn't turn with the entity: positions are always along the world's axes.

### People

```toml
[moves.visitor_comes]
entity = "visitor"
at = 0.5
times = [0, 3]
ease = "linear"
positions = [-4.5, 0, 0,  -0.9, 0, 0]
rotations = 90              # Turned about the up axis: one number for each moment, or three.
blend = 0.5                 # Seconds in which it comes from wherever it was.

[clips.visitor_walks]
entity = "visitor"
at = 0.5
clip = "walk"
loop = true                 # Also fade = 0.3, speed = 1.0.

[clips.visitor_stops]
entity = "visitor"
at = 3.5
clip = "idle"
loop = true
stay = true                 # Goes on after the end. Without it, the clip from before comes back.
```

Move a walker as fast as its feet do, or they slide. The samples' walker makes 1.2 m a second. Use `blend` for the player's character, who may come
from anywhere.

Without a move, a clip's own [root motion](animation.md) carries the person on.

A person with an `animator_graph` gets it back at the end. Since it can't fade into a clip, change to the first clip
on a cut.

### Faces

```toml
[faces.keeper_smiles]
entity = "keeper"
key = "smile"               # A shape key of its model.
at = 3.0
times = [0, 0.4, 2, 2.6]
values = [0, 0.8, 0.8, 0]   # From 0 for none of it to 1 for all.
```

The entity needs a `face` ([Faces, hair and cloth](faces.md)). At the end, it shows what it did before.

### Lights and sounds

```toml
[lights.lamp]
entity = "lamp"
at = 6.9
times = [0, 0.1, 0.25, 0.7]
intensity = [0, 1.8, 0.4, 2.5]      # And colors, three numbers for each moment.

[sounds.lamp]
at = 6.9
sound = "assets:/sounds/click.wav"
entity = "lamp"                     # Heard from there. Also volume, group, and loop, until the end.
```

Lights stay as the cinematic leaves them.

### What they say

The lines are in a story ([Conversations](dialogue.md)). The file has a table for each line, and one more that ends the
last:

```toml
[talks.first]
at = 4.5
place = "meeting"     # Begins there.
wait = "line"         # Time stands still until the player has gone past it, or answered.

[talks.second]
at = 4.6              # The next line, 3 seconds long.

[talks.over]
at = 7.6
```

- Without `wait`, a line lasts until the next table. A player who goes on sooner is a line ahead, and the cinematic catches up.
- `wait = "end"` waits for the whole conversation, which the player then goes through alone. One table is enough.
- When the story offers answers, the next line always waits for one.

Show the lines as in any conversation, and have a press call `advance()` or `choose()`.

### For the game

```toml
[events.door_opens]
at = 8.0

[values.black]
times = [0, 1.2]
values = [1, 0]
```

```cpp
for (const std::string& event : m_cinematics.events()) {
    if (event == "door_opens") { ... }
}
// A black element over the whole screen, in your interface.
ui.set_opacity(document, "black", m_cinematics.value("black"));
```

A value is 0, or what you give as the second argument, while no cinematic plays. So to end in black, have the game
keep it black from an event on.

## Skipping

`skip()` goes to the end at once, or to where the player has to answer. Everything is left as if it had been played: people are
where they end up, lights are on, and the events come, all in one update. Only the sounds are left out. `stop()` ends it where it is.

## Changing it while the game runs

Save the file, and it plays again from the start. To work on a late shot, skip to an answer, or move `at` for a while.

## When something is wrong

- **`play` fails:** the message says which setting, and why.
- **Someone doesn't move, or has no clip:** the log says which name the scene or the model doesn't have.
- **A person slides:** the move and the clip have different speeds, or the move isn't `"linear"`.
- **Nobody speaks:** no conversation was given to `initialize`, or it has no story open.

[ADR 0197](../adr/0197-cinematics.md) records the design.
