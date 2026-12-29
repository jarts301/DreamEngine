# 0160. Cameras that follow a character

- Status: Accepted
- Date: 2026-12-28

## Context

A third-person game needs a camera that stays behind its character, out of the walls and steady on
stairs. There are two habits, and a game may want both: close over the shoulder, to look and aim, and
further back, turning around the character, with an enemy kept in view. Each sample has moved its
camera by hand so far.

## Decision

**An interface, `camera_rig`**, takes where the character is and how the player turned the camera, and
gives back where the camera is and its field of view. It asks the game how far a ball can go in the
level, so it depends on no physics.

- `third_person` has both views, `OverShoulder` and `Orbit`, and glides from one to the other. Over
  the shoulder it comes closer to aim. In either it can lock on to a point. It goes to the shoulder
  first and back from there, so a wall beside the character brings it in behind the character. It comes
  nearer at once and goes back slowly. Its distances, field of view and times are settings.
- `null` leaves the scene's camera where it is, for fixed cameras.

One module with two views, rather than two modules: a game changes between them while it runs, and
the change is what has to look right.

**`runtime::FollowCamera` joins it to the rest**: the mouse and the stick, the character's entity,
`Physics3D::cast_shape` for the walls, and the world's active camera. `walk()` turns the player's
movement into a direction over the ground, as the camera sees it.

## Consequences

- A game with a camera of its own kind writes a `camera_rig` module, and keeps `FollowCamera`.
- With a physics backend without shape casts, the camera goes by a ray, and can come nearer to
  corners than it should.
- Cameras that a story moves come with the plan's cinematics, not here.
