# 0199. Hair and cloth that swing

- Status: Accepted
- Date: 2027-01-01

## Context

Hair, coats, straps and tails that stay stiff make a person look like a statue that slides. Animating them by hand in every
clip is a lot of work, and is wrong as soon as the game turns someone around or blends two clips.

## Decision

**An interface, `spring_bones`, swings chains of joints.** The artist puts a few bones down a ponytail or a strip of a coat, and
the clips leave them alone. After the clips have posed the body, the module turns those joints to where they have swung.

- `damped` holds the end of each bone by a spring to where the clips have it, as seen from the bone before, and keeps its
  length. It works out each step from how the spring will be at its end, which stays calm at any stiffness, and takes
  steps of 1/120 s, so it looks the same at 30 and at 144 frames a second.
- `null` leaves the joints to their clips.

**Chains feel only how gravity differs from when they were made.** The artist models hair as it hangs, with its weight in it. If gravity
pulled on it as well, it would sag. So it counts nothing while its wearer stands, and pulls to the side once they lie down.

**Balls, and lines of balls, on joints keep chains out** of a head or a leg. Hair often begins inside such a ball. Each bone
may always come as near as it was made, so that it doesn't jump away at the start.

**In the runtime, `SwingingJoints` is a `PoseAdjuster`**, as [feet](0183-inverse-kinematics.md) and [falls](0184-ragdolls.md) are. It
comes after them, so the hair of someone who falls falls too. A `swinging` table in the scene names the joints, and the
scene's `wind` blows on them.

## Alternatives

- **Cloth as a mesh of threads**, as Jolt's soft bodies have. Right for a flag or a wide cape, and it needs its own vertices, much more
  time, and care for each piece of clothing. It can come later beside this.
- **Bones in the physics world**, as for a limp body. Small, light things on long chains shake there, and every strand
  would be a body.
- **In a shader, by the wind alone**, as for plants. It doesn't know that its wearer stopped.

## Consequences

- Chains don't touch each other, the walls or other people.
- Two strips of a coat can come apart when they swing differently. Use the same settings for both, and skin the cloth between them to
  both.
- Each chain costs the same whether it is near or far. Turn `enabled` off for people far away.
- What swings is a little different at different frame rates, so games over a network shouldn't send it.
