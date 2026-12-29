# 0162. Weapons that hit what they pass through

- Status: Accepted
- Date: 2026-12-28

## Context

A sword goes through a person in a few hundredths of a second. At 30 frames a second it can be on one
side in one frame and on the other in the next, touching nobody in either. A physics sensor has the
same gap, and moves in physics steps while weapons move with animations, each frame.

## Decision

**An interface, `hit_detection`**, takes weapons and parts of bodies as capsules, each where it was
last frame and where it is now, and gives back which touched, when, and where, the earliest first.

- `sweep` goes along the whole way between the two frames, by steps no longer than the gap left, so
  it doesn't pass through anyone. A shape that turned goes around the point it turned about, so the
  tip of a sword follows its arc and not the shorter straight line.
- `null` finds nothing.

It depends on no physics module, since a capsule against a capsule needs none, and a game with
fights may have no physics. All weapons are compared with all parts, which is quick for the few that
swing at once: nothing is compared while none does.

**In the runtime, `Hits` joins it to entities.** A `Weapon` hits only from `begin` to `end`, which a
game calls at events of its attack's clip. A `HurtBox` is a part of a character, usually on one of
its joints. Whoever stands at the top of their parents owns them. A swing hits each character once,
at the part it touched first. `stop_at_walls` leaves out hits with a body between the weapon's hand
and the point, with a ray in `Physics3D`.

What a hit does, such as taking health, is the game's.

## Consequences

- A swing that begins and ends within one frame still counts.
- Between two frames a weapon is taken to turn evenly the shorter way. One that turns more than half
  around in a single frame is taken to have gone the other way.
- A character put somewhere else at once counts as having passed through all between, unless the
  game resets its boxes' `before`.
- A fight kept alike on two computers ([ADR 0120](0120-rollback.md)) needs a module with
  fixed-point numbers.
