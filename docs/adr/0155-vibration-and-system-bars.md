# 0155. Phones that vibrate, and no system bars over a game

- Status: Accepted
- Date: 2026-12-27

## Context

Toppler Valley shakes a gamepad when boxes break, and could do nothing on a phone, where most of its
players are: `App::rumble` reaches gamepads alone. Android also kept its status and navigation bars
over the game, taking space from the interface and one tap away from leaving a match.

## Decision

**Vibration is an interface of its own, `vibration`**, not part of `input_device` or `platform`. On
Android it needs a permission, `VIBRATE`, and only the games that list the module ask for it.

- `sdl3_haptic` uses an Android phone's vibrator through SDL, whose Java side the `sdl3` platform
  module already brings. It ignores what else SDL lists, such as wheels and controllers, so
  elsewhere it doesn't start.
- `core_haptics` uses an iPhone's Taptic Engine through Apple's framework, since SDL has nothing for
  it. It works on a queue of its own, as starting the engine takes a while. iPads have none.
- `null` does nothing.

A game calls `App::vibrate(strength, milliseconds)`. One strength and one length is what every phone
can do. Patterns and the effects that only some phones have can be added when a game needs them.
`App::can_vibrate` says whether to show the player a choice to turn it off, which the game keeps.

**Hiding the bars is a setting, `[app] hide_system_bars`**, read as the window is made, like
`orientation`. It is a property of the platform's window, with nothing to swap, so it isn't a module.
`sdl3` makes the window full screen, which on phones changes only the bars. Swiping from the screen's
edge shows them for a moment. It is off unless asked for, so that no game changes by updating;
games made from the template have it on.

Rejected: changing it while the game runs. SDL may wait half a second for Android as it does, and no
game has asked for it.

## Consequences

- `safe_area` still leaves out the camera's cutout with the bars hidden.
- A phone whose motor has a single strength vibrates at that one for any strength, so a game should
  make a hit feel weaker with a shorter vibration too.
- The player's own settings win: with vibration off in the system, `vibrate` returns true and
  nothing is felt.
- `core_haptics` hasn't been compiled or tried yet: that takes a Mac and an iPhone.
