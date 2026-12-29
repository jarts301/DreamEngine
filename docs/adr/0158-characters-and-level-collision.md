# 0158. Characters that walk, and levels to walk on

- Status: Accepted
- Date: 2026-12-28

## Context

`physics3d` has boxes, balls and capsules that fall and push one another. A game with a person to
control needs more: walls and floors in any shape, stairs, slopes, crouching under things, and
queries that leave some bodies out. A capsule body moved by forces slides down slopes, catches on
steps and tips over.

Games already use the interface, so what they have now must stay as it is.

## Decision

**The interface grows; nothing in it changes.** The new functions of `PhysicsWorld` have bodies that
refuse, and `features()` tells which ones a backend has: `level_shapes`, `layers`, `shape_casts` and
`characters`. A backend written before this compiles and works.

- **Shapes:** `ConvexShape`, the skin around some points, and `MeshShape`, triangles as they are, for
  static and kinematic bodies.
- **Layers:** each body is in some of 32 layers and collides with some. Two bodies meet only if each
  takes the other. All are in one, and collide with all, unless told otherwise.
- **Queries:** rays with a `QueryFilter`, of layers and a body to ignore, and `cast_shape`, which
  moves a shape until it hits something.
- **Characters:** an upright capsule that is told a velocity and goes there, along walls, up steps
  and slopes it can climb, and with the ground it stands on. The game decides the velocity, gravity
  included. It pushes what it can, and others find it as a body.

`jolt` does all of it, with Jolt's `CharacterVirtual`. Climbing steps is the module's own: Jolt's
`WalkStairs` stops at each step it doesn't find steep, which shows as a stutter on stairs. `null` has
characters that go where they are told. `impulse` is frozen, so it reports none of them.

**In the runtime, a character is the component `Character3D`**, `character` in a scene. The game says
where to walk and when to jump; `Physics3D` adds acceleration and gravity, and moves the entity.
Bodies in scenes can take their shape from a model, with `shape = "mesh"` or `"convex"`, and name
their layers, which `[physics3d] layers` lists.

Rejected:

- **An interface of its own for characters.** They need the inside of the physics world, so each
  backend would have needed a second module that knows the first.
- **Moving characters in the runtime with `cast_shape` alone**, for any backend. Jolt's handles
  corners, lifts and pushing, which took its authors years.

## Consequences

- A test plays a scene of boxes, balls and joints and compares it with numbers from before this
  change, so games that use none of it move as they did.
- Code that visits `physics3d::Shape` has two more kinds to handle, or it doesn't compile.
- The Transform's scale doesn't change a model's shape, as with the other shapes: collision models
  are made at their real size.
- Characters aren't in rollback: Jolt's world still can't be saved and loaded there.
