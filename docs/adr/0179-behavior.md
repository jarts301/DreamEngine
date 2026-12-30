# 0179. Deciding what to do

- Status: Accepted
- Date: 2026-12-29

## Context

An enemy patrols, looks into noises, chases, attacks, searches and gives up. Written by hand, that is
a tangle of flags in each game, and changing how an enemy feels needs a programmer and a build.

## Decision

**A `behavior` interface** reads a plan from a file, runs a mind for each one that follows it, and asks
an actor to carry out named actions with settings. The game gives values, such as `sees` and
`distance`, for the plan to choose by.

- `tree` reads a behavior tree in TOML: nodes that do an action, take the first that can be done, go
  through steps, do several at once, or choose by chance. Any node can have conditions, a time to
  wait before it is done again, and a longest time.
- `null` does nothing.

**What is more important interrupts.** `tree` looks each frame at whether something further up in a
`first` can be done. A node marked `keep`, such as a swing, is finished first.

**`runtime::Behaviors` joins it to the rest.** It sets the values that come from what the entity
perceives, and has actions to go somewhere, turn, wait and forget. The game adds its own, such as an
attack, with `on`. The files reload while the game runs.

**The file's format is the module's.** A game that prefers another way to decide, such as scoring what
is worth doing, brings a module that reads its own.

## Alternatives

- **A scripting language.** It could do more, but would be another language to learn, debug and secure.
  Actions in C++ cover what a file can't say.
- **States with changes between them,** as animation has ([ADR 0161](0161-animation-graphs.md)). Each
  state must then name every other that can interrupt it.
- **A library.** The few that fit the licenses bring a format in XML and threads of their own, for
  what is a few hundred lines here.

## Consequences

- A mistake in a file is logged with its place, and its enemies stand still.
- An action that nothing carries out is logged, and counts as failed.
- There is no picture of the tree in the editor yet. `Behavior::doing` says where in it an entity is.
