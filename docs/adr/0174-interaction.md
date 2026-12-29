# 0174. Things to use

- Status: Accepted
- Date: 2026-12-29

## Context

Players open doors, pull levers and pick things up. In each game that is the same small problem:
which of the things nearby is meant, without flickering between two, and not through a wall.

## Decision

**An `interactable` component** says that something can be used, from how far, how long the button is
held, and an `action`, a word for the game to tell a lever from a key.

**An `interaction` interface chooses among those in reach.** `nearest` weighs how near a thing is
against how far it is from where the player looks, and leaves out what is behind them. The one chosen
before keeps a small advantage. `null` never offers anything. A game of another kind, such as one
with a pointer, brings its own module.

**`runtime::Interactions` does the rest:** it finds the candidates, leaves out those behind a wall
with a ray, counts how long the button is held, and publishes `Interacted` once for each press.

**What it does is the game's.** The engine opens no doors and has no inventory.

## Alternatives

- **Trigger volumes in physics.** They tell what is near, but not which of two is meant, and each
  thing would need a body.
- **A ray from the camera.** It suits a first-person game. Over the shoulder, a key on the floor is
  nearly impossible to point at.

## Consequences

- The engine shows no text. The game looks up what to say for an `action`, in the player's language.
- Each thing in reach costs one ray a frame, which is a handful.
