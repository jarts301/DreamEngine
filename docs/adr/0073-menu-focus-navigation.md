# 0073. Stepping through menus with a gamepad

- Status: Accepted
- Date: 2026-12-04

## Context

Menus made with the `ui` interface (ADR 0012) followed the pointer and touch. A player with only a
gamepad, as on Steam Deck, a TV or a phone with a controller, could not reach a button: ADR 0035
left focus navigation in the `ui` modules for later, and games bound actions for what their menus
did instead.

RmlUi 6.3 already moves the focus with the arrow keys to the nearest element in that direction,
from an element whose style gives it `nav: auto`, and clicks the focused element on Enter. It
gives the focus only to elements with `tab-index: auto`, which form controls have and `<button>`
hasn't, and marks focus moved from keys with `:focus-visible`.

## Decision

### The interface

`ui::GameUi` gains two functions:

- `navigate(step)`, with `Navigation::Up`, `Down`, `Left`, `Right` and `Accept`: moves the focus, or
  changes the focused control, such as a slider with Left and Right, and Accept clicks the focused
  element. With nothing focused in a visible document, the first step focuses the first element.
- `focus_first()`: unless an element of a visible document has the focus, gives it to the first that
  takes it, in the frontmost visible document with one, preferring one marked `autofocus`.

Both return whether the interface used them. `rmlui` implements them; `null` and `markup` return
false, as the markup library, frozen (ADR 0023), gives focus to text fields alone.

### In `rmlui`

When a document loads, its buttons take the focus, unless its style sheet sets their `tab-index`,
and every element that takes the focus gets `nav: auto`, unless the style sheet sets one of its
`nav-` properties. A document marks an element that shouldn't take the focus, such as a heads-up
display's pause button meant for touch, with `tab-index: none`.

`navigate` sends the arrow key, or Enter, to the focused element, as RmlUi's own keys do, and the
focus moves with `:focus-visible`. A text field keeps arrow keys for its caret, so for one the key
goes to its document instead, which moves the focus out of it. An arrow key from the keyboard with
nothing focused focuses the first element, as the d-pad does, and the interface keeps the key.

### Menu actions, and the runtime

Every project has six actions for menus, bound to the gamepad unless the project binds them
itself, as other actions are:

| Action | Default |
|---|---|
| `ui_up`, `ui_down`, `ui_left`, `ui_right` | The d-pad and the left stick |
| `ui_accept` | `gamepad:south` |
| `ui_back` | `gamepad:east`, for the game to go back a screen with |

Keys reach interfaces as keys, so the defaults leave them out, and a project that adds a key to
these must leave it out of the interface's keys. An empty list leaves an action unbound.

`runtime::MenuSteps` turns the actions into steps: one when a direction is pressed, and again
while it is held, after 0.4 s and then every 0.1 s, as a held key repeats. `UserInterface::update`
gives the steps to the interface before laying it out, so what they do arrives as this frame's
events. While the player last used a gamepad, it also calls `focus_first()`, so a menu shown gets
the focus on its first element; with the mouse or touch, nothing is focused until a step is taken.
`focus_first()` only searches again once documents are shown, hidden, closed or changed.

### The sample

The `ui` sample marks the focused button, slider and checkbox in its style sheet, goes back a
screen with `ui_back`, and takes `[demo] steps`, such as `["down", "right"]`, which its checks use
to show the music slider focused and stepped right.

## Checks

- `rmlui` tests step through a menu of a button, a slider and a text field: the first step
  focuses the button, Accept clicks it, Right moves the slider by its step, Down reaches the text
  field and Up leaves it. A second document over the first gets the focus at its `autofocus`
  button, skips one its style sheet gives `tab-index: none`, and once hidden, an arrow key focuses
  the menu below and is kept by the interface. Hidden menus take no steps.
- Runtime tests: the menu actions are on the gamepad by default, a project's own replace them, and
  an empty list unbinds one. `MenuSteps` steps on a press, again after 0.4 s and every 0.1 s while
  held, once for a long frame, at once for another direction, and with the stick as the d-pad.
  `UserInterface` doesn't touch the focus without a gamepad.
- The `ui` sample's check shows the music slider focused and stepped to 65%, and matches on
  Vulkan, Direct3D 11 and 12, OpenGL, OpenGL ES and WARP. Every other sample's picture is
  unchanged.
- With an Xbox 360 controller on the development PC, the `ui` sample's menus were tried by hand
  and worked: the focus shown, steps with the d-pad and stick, Accept, sliders and going back. The
  run logged the controller and no error.
- On a Galaxy A52s with Vulkan and OpenGL ES, the check's steps focus and move the slider as on
  the PC. With a PS4 controller over Bluetooth, which SDL named, the menus were tried by hand and
  worked, as the first gamepad on a phone (ADR 0035 hadn't tried one).

## Consequences

- Menus made with `rmlui` work with a gamepad without code; a game only styles `:focus-visible`
  and reads `ui_back`.
- Documents decide what takes the focus with `tab-index` and where a step goes with `nav`, so a
  button meant for touch, such as a pause button on a heads-up display, needs `tab-index: none`,
  or the focus can land there mid-game.
- Every project has the six `ui_` actions; a game that used those names for something else now
  shares them with its menus.
- Menus with `markup` still need the pointer or touch.
- Text fields can be stepped to but not typed in without a keyboard: an on-screen keyboard is
  later work. Rebinding in a settings menu, which builds on this, is the next step.
