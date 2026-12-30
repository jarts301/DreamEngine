# 0183. Poses that fit where they are

- Status: Accepted
- Date: 2026-12-29

## Context

A clip is made on flat ground, looking straight ahead. On stairs and slopes, one foot hangs in the air
and the other is inside the step. Heads that never turn make people look like dolls. No clip can know
the place it will play in, so something must bend the pose afterward.

## Decision

**An interface, `inverse_kinematics`**, changes a pose that the clips have made. It has two functions:
`reach` brings the end of a limb to a place, and `aim` turns a chain of joints toward a direction.

- `analytic` works a limb of two bones out with the cosine rule. Bones keep their length, and a knee
  keeps the way it bends. A turn is shared among the joints as the game says, in angles round and up,
  so that heads don't lean.
- `null` leaves every pose as it is.

**`Animation` has a place for what changes poses.** A `PoseAdjuster` sees each pose after its clips and
its root motion, and before it is drawn. Things held by a joint, such as a sword, follow the changed
pose. Without one, nothing is different from before.

**In the runtime, `InverseKinematics` decides where to.** A `Legs` component casts a ray down at each
foot, moves the foot by as much as the ground there is over or under the character's own, lays it on
the slope, and lowers the hips so that the lowest foot reaches. A `LookAt` turns the head toward an
entity or a point, up to a limit, and gives up on what is behind. Both ease in and out.

A character counts as standing for a fifth of a second after it leaves the ground, unless it jumps:
stairs lift it off for a moment at each step.

## Alternatives

- **The module finds the ground itself.** It would depend on physics, and every module would have to
  ease feet the same way again.
- **Solving the whole body at once.** It is for reaching with hands and climbing, costs more, and can
  be another module.
- **ozz's own solvers.** They only work on poses that ozz made, and a game may use another module.

## Consequences

- Each foot costs a ray a frame. A game can turn `Legs` off for those far away.
- A foot is one point, its ankle. Toes can go into the next step's edge.
- Hands that hold a rail or a second grip can use `reach` in a game's own `PoseAdjuster`.
