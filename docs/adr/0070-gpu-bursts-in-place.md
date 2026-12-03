# 0070. GPU particle bursts each from their own place

- Status: Accepted
- Date: 2026-12-03

## Context

`ParticleSystem::burst(emitter, transform, count)` gives off particles from where `transform`
places the emitter. The `cpu` module does so at once. The `gpu` module (ADR 0066) only keeps count
until the frame is drawn, and then gives off every newborn of a step from one place: it kept a
single transform per emitter, which each `burst` overwrote. So several bursts from one emitter in
one frame, moved between them, all came from the last place asked for. The characters sample
(ADR 0069) met this when both walkers stepped in the same frame and one dust emitter was moved to
each foot: with `gpu`, both puffs appeared at the second foot.

## Decision

- **Each owed burst keeps its transform**, with its count and moment. Bursts the cycle owes keep
  the one `update` was given. Bursts asked for at the same moment from the same place still merge
  into one.
- **Bursts from where the emitter is stay in the step's dispatch**, as before, so effects that
  burst where they stand, such as the particles sample's explosion, record exactly what they did.
- **A burst from elsewhere gets a dispatch of its own** after the piece of the step its moment falls
  in: the same simulate shader, with its transform, a time step of 0 so the living don't move
  again, and its particles as the newborn, in the ring's next slots and with the next random
  numbers. Its particles are as young as those born with the piece. It costs one more dispatch over
  the emitter's slots, only for bursts away from the emitter.
- **Emitters with `local_space`** draw their particles where the emitter is, so their bursts stay
  in the step's dispatch, from the emitter's place.

## Checks

- A module test records a frame with bursts from three places, one of them where the emitter is:
  three dispatches, the step's with the burst from its own place, then one for each other place
  with its transform, count, slots and random numbers. Without the fix it gets one dispatch. A
  `local_space` emitter keeps one.
- The characters sample goes back to one dust emitter moved to each foot. Its picture shows both
  walkers' puffs with `gpu`, and matches on Vulkan, Direct3D 11 and 12, OpenGL, OpenGL ES and WARP;
  the particles and GPU particles samples' pictures are unchanged. The Galaxy A52s and the Redmi
  Note 10S show both puffs with Vulkan.

## Consequences

- One emitter can serve every footstep, hit or impact in a frame, wherever each is, with either
  module, as `burst` always promised.
- Many bursts from different places in one frame cost a dispatch each; a game giving off hundreds
  a frame from one emitter would want them batched into one dispatch with a list of places, which
  is left until one does.
