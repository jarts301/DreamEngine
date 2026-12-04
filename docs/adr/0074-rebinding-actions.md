# 0074. Rebinding actions while the game runs

- Status: Accepted
- Date: 2026-12-04

## Context

Actions were bound in the project's configuration and stayed so (ADR 0035). Players expect to
choose their own keys and buttons in a settings menu, and need to: for comfort, for a keyboard
layout or a gamepad the game wasn't made with, for accessibility, and for Nintendo's habit of
confirming with east. ADR 0073 made settings menus usable with a gamepad, so a controls screen can
now be stepped through with the gamepad it rebinds.

## Decision

### In `InputActions`

- `bindings(action)` gives an action's bindings as the configuration writes them, with face
  buttons by position and keys in lower case, so `"gamepad:a"` reads back as `"gamepad:south"`.
- `set_bindings(action, bindings)` replaces them, and changes nothing if the action isn't in the
  configuration or a binding isn't recognized. Inputs keep their own state, so an input held as it
  is bound counts as pressed only once pressed again.
- `reset_bindings()` puts every action back as the configuration has it.
- `pressed_binding(prefix)` gives the first input that went down this frame whose binding starts
  with the prefix, such as `"key:"` or `"gamepad:"`, and `any_down()` whether anything is held, so a
  game can wait for the player to let go of what opened the rebinding before catching the next
  press. Touch isn't offered, as it is the whole screen.
- `saved_bindings()` writes the actions whose bindings differ from the configuration's as an
  `[input.actions]` table, and `load_bindings(text)` applies one, skipping, and describing, actions
  no longer in the configuration and bindings not recognized, so a game updated since still starts.

`binding_label(binding, kind)` names a binding for players: `"Space"`, `"Left stick up"`, and face
buttons, shoulders, triggers and the start and back buttons as the gamepad's family labels them,
such as `"A"`, `"Cross"` or `"B"` for `"gamepad:south"`.

### In the App

`App::input()` has a non-const form, for rebinding. `App::save_bindings()` writes
`saved_bindings()` to `user:/input_bindings.toml`, emptying it when nothing differs, and
`App::run` reads that file over the configuration's bindings as it starts, logging a warning for
each entry skipped. Bindings are the player's, so they live with saves, not in the project; a
project's own changes to its configuration still reach players, for the actions they haven't
rebound.

### Catching a press without the menu taking it

`UserInterface::set_input_enabled(false)` stops the interface taking keys, the pointer, touch and
menu steps, while a controls screen waits for the press to bind, so pressing the d-pad to bind it
doesn't also move the focus. A direction held as input comes back steps only once pressed again.

### The sample

The `ui` sample's settings open a Controls screen: Pause, Spin, Accept and Back, each with a key
and a gamepad cell showing its binding named for the gamepad in hand. Clicking a cell waits for
the player to let go, then binds the next key or gamepad input; anything else pressed, or five
seconds without a press, leaves it as it was. Another action on the screen bound to the new input
takes the old one, so the two swap. Reset to defaults calls `reset_bindings()`. Every change is
saved. Holding Spin, space or the west button by default, spins the crates faster.

## Checks

- Runtime tests: every binding there is reads back as written, the Xbox letters as positions; an
  action rebound follows its new inputs; an unknown action or binding changes nothing. Only what
  differs from the configuration is saved, a fresh start reads it back to the same text, actions
  gone and bindings unknown are skipped and told, and reset puts everything back.
  `pressed_binding` gives a key and a gamepad button pressed together by their prefixes, not touch,
  and only in the frame they went down. Labels name keys, the mouse, and each family's buttons.
- An App started with a saved file has the player's binding, skips an action no longer
  configured, and `save_bindings` writes the new one.
- The `ui` sample's settings picture, now with the Controls button, matches on Vulkan, Direct3D 11
  and 12, OpenGL, OpenGL ES and WARP. Its Controls screen was looked at from a check run, three
  steps down from the first cell landing on Back's key cell past Accept's fixed one.
- By hand, with an Xbox 360 controller on the development PC and a PS4 controller on a Galaxy
  A52s, the Controls screen was tried, rebinding, swapping, cancelling, reset and the bindings
  kept for the next run, and reported working. Neither run logged an error or a warning.

## Consequences

- Players can choose their own keys and buttons, and Nintendo's confirm on east is a rebinding
  away.
- Each game makes its own controls screen: which actions it lists, how conflicts resolve, and how
  to cancel are its choices, which the guide and the sample show.
- Bindings saved are the player's and outlive updates; an action renamed in an update loses the
  player's binding for it, with a warning.
- One set of bindings for every gamepad; per-player bindings, for local multiplayer, are later
  work, as is binding a chord of two inputs.
