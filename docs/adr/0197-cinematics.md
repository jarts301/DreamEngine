# 0197. Scenes that play by themselves

- Status: Accepted
- Date: 2027-01-01

## Context

Two people meet, a door gives way, something looks in through the window. For a few seconds the game takes the camera,
moves people, and says and plays what belongs there, all at the right moment. The engine has every part of it: cameras,
clips, lights, sounds and, since [ADR 0196](0196-dialogue.md), conversations. But each game had to put them
together in code, where changing a moment by half a second needs a programmer and a build.

## Decision

**An interface, `cinematics`, decides what happens when.** It reads a file, and as time goes on it tells a `Stage` what to
do: show this view, put this person there, play this clip, go on to the next line. It knows entities only by their names and
touches nothing itself, so it can be tested without a scene, and another module, such as one that reads an editor's
format, needs only to decide. How a file is written is the module's own.

- `timeline` reads a table for each shot, move, clip, light, sound, line, event and value.
- `null` plays nothing: every cinematic is over as it begins.

**The runtime's `Cinematics` carries it out.** It borrows the game's own camera rather than adding one: the ears of the
player and the settings of the lens stay with it, and the game's code for its camera goes on as always. What that code
writes meanwhile is kept, and shows again at the end, by a cut or a blend.

**Values go from one moment to the next by a curve that never goes past them.** It is at rest at both ends (Fritsch and
Carlson's monotone cubic curve). The usual curves through points swing out: a camera would dip through the floor
before it stops.

**Time waits for the player.** A line can hold it until the player has gone past. Where the story offers an answer, it always waits,
as the next line depends on it. Each step of a conversation in the file is one line. When the player goes on by
themself, that step counts as done, so nothing is missed.

**A skipped cinematic leaves all as if it had been played.** People stand where they end up, lights are lit, the game gets
every event, and the story goes through its lines. It stops where the player has to answer. Only the sounds are left out.

**For the game, there are events and values.** An event says that it is time for something the file can't do, such as opening a
door for good. A value is a number over time with a name, such as how dark the screen is. What it means is the
game's. `ui` gets an optional function for them, `set_opacity`, which `rmlui` has.

## Alternatives

- **A list of steps, each after the other,** as in many adventure games. Easy to write, but things that overlap, such as a
  camera that moves while two people speak, get hard to follow.
- **Made in a 3D editor, and loaded as one large animation.** Best for what an artist moves by hand, and clips from there
  work already. But then each change of a moment needs the artist, and the lines and the player's answers don't fit in.
- **A timeline to draw in the engine's editor.** It is what one wants in the end, and it needs a file format and something to
  play it first. That is this.
- **A camera of its own for the cinematic.** Nothing to give back, but the listener, and what follows the active camera, would
  have to be told to change over, and a blend would need both.

## Consequences

- A cinematic is changed while the game runs: saving its file plays it again from the start.
- A character whose clips an `animator_graph` chooses changes to a clip at once, as the graph's blend can't fade into one.
  Begin with a cut to hide it.
- Where a person is moved and plays a walk, both speeds have to be the same, or the feet slide.
- There is no picture of the timeline. Long files are hard to keep in one's head.
