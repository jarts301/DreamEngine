# 0075. An on-screen cursor for aiming with a stick

- Status: Accepted
- Date: 2026-12-04

## Context

Games that aim with the pointer, such as Toppler, read `pointer_position()` when an action is
pressed and aim at that pixel. ADR 0035 gave gamepads actions, but such games only bound buttons:
a stick has no position on the screen, so nothing could be aimed. Each game drawing and moving a
crosshair of its own would repeat the same code, and players on a phone with a controller, a TV
or a Steam Deck couldn't play those games at all.

## Decision

### The cursor moves the pointer

`InputActions` has an aiming cursor, off unless turned on:

```toml
[input.cursor]
enabled = true      # On as the game starts. Games with menus turn it on and off in code.
speed = 1.0         # Screen heights a second, with the stick pushed all the way.
```

While it is on, `cursor_left`, `cursor_right`, `cursor_up` and `cursor_down` move the pointer, the
same position the mouse and touch move, so a game reads `pointer_position()` as it always has.
Every project has these actions, on both sticks, unless it binds them itself, like the menu
actions (ADR 0073). The App moves the cursor once a frame, after reading the gamepads and before
the game's updates, and keeps it on the surface. Speed goes with the square of how far the stick is
pushed, so a little push aims finely and a full one crosses the screen in a second. The cursor
starts in the middle of the screen, unless the mouse, a finger or `set_pointer_position` put the
pointer somewhere first, and goes on from wherever the mouse or a finger leaves it.

The press that aims is the game's own action: Toppler binds
`throw = ["mouse:left", "touch", "gamepad:right_trigger", "gamepad:south"]`.

`set_cursor_enabled` turns the cursor on and off, and `cursor_visible()` says whether it is on and
the player last used a gamepad or moved the cursor, rather than moving the mouse or touching the
screen.

### Menus and aiming share the sticks

The left stick both aims and steps through menus. While the cursor is on, `UserInterface` takes no
menu steps and gives no element the focus, so a game turns the cursor on while the player aims and
off while a menu is shown. Toppler does so from its screen: on while playing, off on the title,
level select, pause and result screens. Its style sheet now marks the focused button and slider
with `:focus-visible`, which it lacked, so gamepad players see where they are in its menus, and
its HUD's Menu button, for touch and the mouse, takes no focus.

### The reticle

While `cursor_visible()`, `UserInterface` draws a reticle at the cursor: a light ring with a dark
edge around a dot, 32 pixels across at a display scale of 1, so it shows on light and dark scenes.
It is drawn as triangles on a layer of its own, `UiLayer::Cursor`, between the game's interface and
the developer tools, so it works with every `ui` module and every renderer that draws interfaces.
`append_reticle` is public, for a game that draws the same reticle elsewhere.

The cursor's moves reach the `ui` backend as the mouse's do, so `wants_pointer()` says whether the
reticle is over the interface, such as Toppler's Menu button, and the game doesn't throw there.

### Where it lives

The cursor is part of the input actions and the interface helper in the runtime, as the menu steps
(ADR 0073) and rebinding (ADR 0074) are, not a module: it turns actions into a position and draws
through the `ui` layers the renderer module already draws, with nothing to choose between per
platform. The modules it uses, `input_device`, `ui` and `renderer`, stay swappable.

## Checks

- Runtime tests: the cursor starts in the middle, moves half a screen height a second at a speed
  of 0.5 pushed all the way and a quarter of that pushed halfway past the deadzone, aims with the
  right stick too, stays on the surface, also after it shrinks, and goes on from where the mouse
  left it; a mouse move hides it and a repeated position doesn't; turned off, or never turned on,
  the sticks leave the pointer alone; a bad speed or `enabled` is refused; a project's own binding
  for a cursor action moves it.
- `UserInterface` takes no menu steps while the cursor is on, tells the backend where the cursor
  is relative to the safe area, once for each move, draws the reticle on its layer, and clears it
  and steps again once the cursor is off. The reticle's triangles reach 16 pixels out times the
  display scale.
- Toppler's pictures match on Vulkan, Direct3D 11 and 12, OpenGL, OpenGL ES and WARP, as do the
  `ui` sample's and the arcade's, so nothing is drawn without a gamepad.
- By hand, with an Xbox 360 controller on the development PC and a PS4 controller on a Galaxy
  A52s, Toppler was aimed and played with the sticks and its menus stepped through with the focus
  marked, and reported working.

## Consequences

- Games that aim with the pointer can be played with a gamepad by binding their aiming action to a
  gamepad button and turning the cursor on. Toppler is; the arcade and the physics demo can be in
  the same way.
- The reticle looks the same in every game. A setting to hide it, for a game that draws its own
  at `pointer_position()`, is later work.
- Aiming in 3D, by turning a camera with the right stick, isn't this: it is an ordinary use of
  `axis()`.
