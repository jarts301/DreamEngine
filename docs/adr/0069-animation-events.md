# 0069. Animation events

- Status: Accepted
- Date: 2026-12-03

## Context

Games need to know when a clip reaches a moment: a foot lands, a sword's swing connects, a hand
lets go of a ball. Timing those in game code by the clip's time breaks as soon as the clip is
remade, played at another speed or backward, faded into, or passed over in one long frame. Events
are the second of the character steps the roadmap puts first in Phase 12, after root motion
(ADR 0068).

## Decision

**Where they are written:** in a small text file beside the model, `<model>.events.toml`, a table
for each clip naming each event and the times, in seconds, it falls at:

```toml
[walk]
footstep_left = [0.0]
footstep_right = [0.5]
```

glTF has no place for them, Blender's markers don't reach the glTF exporter for every clip, and a
text file is easy to write by hand and to change while the game runs. The model loader reads it
with the model, through the asset's file reads, so hot reloading reloads the model when the file
changes, or appears. A clip name the model doesn't have, a time outside its clip, or anything but
lists of numbers is a mistake: the loader warns and leaves the file's events out, rather than
failing the model. Names are free; the game gives them meaning.

**Where they are kept:** `ModelClip::events`, sorted by time, read by
`runtime::read_clip_events`, a pure function the tests call directly.

**Firing:** `Animation::update` collects them as it moves each animator on, and
`Animation::events()` lists them until the next update: the entity, the clip, the event's name and
its time. The rules:

- Only the clip playing fires; one fading out fires nothing. A paused animator or a step of 0 fires
  nothing.
- A step fires what it passes from the time it starts at up to, but not including, where it stops,
  so a moment on a frame's boundary fires once. Played backward, the same, mirrored, in descending
  order.
- A clip that doesn't loop and runs out fires its last moment (its first, backward) too.
- A looping clip fires the moments on both sides of its wrap, in the order passed, and its end and
  start both as it wraps. A step longer than the clip fires each moment once, not once per lap.

**Order:** the game reads the events after `Animation::update`, and after `World::update_transforms`
when it wants to know where the character is, as the sample does to place dust at the foot.

**Not in the animation interface.** Like root motion, it is the runtime's work: the module only
poses, so every module gets events.

## Checks

- Runtime tests: reading the file, sorted, with quoted clip names and integer times; every kind of
  mistake rejected, leaving the clips as they were; events fired forward, up to but not over a
  moment; round a loop's end; once each in a frame of three and a half laps; a clip that doesn't
  loop firing its last moment and then nothing; backward, on both sides of the wrap and through a
  whole lap; only from the clip fading in; nothing while paused or for a step of 0.
- The characters sample's walker has an events file marking each footstep. On each, the sample
  kicks up a puff of dust at the foot with `Particles::burst` and plays a step heard from there,
  and measures how high the foot is above where it rests on the ground. Its null check passes only
  if steps fired and every foot was within 2 cm of the ground when its step fired. It measured 22
  steps, every foot within 0.2 mm.
- Each walker has its own dust emitter: both step in the same frames, and the `gpu` particles
  module gives off every burst one emitter is asked for in a frame from where the last one was
  asked. The sample turns soft particles off, as phones have them: the default 0.5 m fades dust
  this low to nothing, and off it looks the same.
- The sample's held picture, now with dust, matches on Vulkan, Direct3D 11 and 12, OpenGL, OpenGL
  ES and WARP on the PC. The Galaxy A52s and the Redmi Note 10S draw the same moment with Vulkan
  and OpenGL ES; the Redmi's OpenGL ES driver falls back to the `cpu` particles module, whose puffs
  differ in their random details. The Galaxy A57 wasn't connected.

## Consequences

- Footsteps, hits and other moments come from the clip, so they stay in time when the clip is
  remade, sped up, reversed or faded into.
- The events file is one more file beside a model; a model without one has no events.
- Events fire at the update's resolution: a game learns of a moment in the frame that passed it,
  not exactly when. Games wanting the exact place within the frame have the event's time.
- Events of the clip fading out are lost; a long fade from a walk to a run may miss one footstep.
  If that matters, a later step can fire the fading clip's events too, with its weight.
