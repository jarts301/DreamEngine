# Input: actions, keyboards, touch and gamepads

This guide explains how a game reads its player, with the keyboard, mouse, touch screen and
gamepads, how to use gamepads well, menus included, and how to make a phone vibrate. The design is in
[ADR 0035](../adr/0035-gamepads.md); for menus, [ADR 0073](../adr/0073-menu-focus-navigation.md);
for rebinding, [ADR 0074](../adr/0074-rebinding-actions.md); and for aiming with a stick,
[ADR 0075](../adr/0075-aiming-cursor.md); and for vibration and a phone's bars,
[ADR 0155](../adr/0155-vibration-and-system-bars.md).

## In short

- Game code asks about **actions** by name, `jump` or `move_left`, never about a key or button.
  `dream.toml` binds each action to any number of keys, buttons and sticks.
- List `input_device = ["sdl3_gamepad", "null"]` to get gamepads. Without it, `gamepad:` bindings
  are accepted and never pressed.
- Gamepad buttons are named by **position**: `gamepad:south` is the bottom face button, A on Xbox,
  Cross on PlayStation, B on Switch.
- Sticks and triggers are **analog**: `value(action)` says how far, from 0 to 1, and
  `axis(negative, positive)` gives -1 to 1 for movement.
- **Menus** made with the `ui` interface are stepped through with the d-pad or left stick, south
  clicks, and `ui_back` (east) is the game's to go back a screen with. Nothing to set up.
- Games that aim with the pointer turn on the **aiming cursor**, which either stick moves, and
  bind a gamepad button to the action that aims.
- `app.set_mouse_captured` takes the **mouse** to [turn a camera](#a-mouse-that-turns-the-camera).
- `app.vibrate` shakes a **phone**, and `hide_system_bars` clears its bars out of the way.

## Setting up

```toml
[modules.windows]
platform = ["sdl3"]
input_device = ["sdl3_gamepad", "null"]
# ...the rest of the project's modules.

[modules.android]
platform = ["sdl3"]
input_device = ["sdl3_gamepad", "null"]

[input]
stick_deadzone = 0.2     # Optional. Of the stick's reach, around its centre.
trigger_deadzone = 0.1   # Optional.

[input.actions]
jump = ["key:space", "touch", "gamepad:south"]
pause = ["key:escape", "key:back", "gamepad:start"]
move_left = ["key:a", "key:left", "gamepad:left_stick_left", "gamepad:dpad_left"]
move_right = ["key:d", "key:right", "gamepad:left_stick_right", "gamepad:dpad_right"]
move_up = ["key:w", "key:up", "gamepad:left_stick_up", "gamepad:dpad_up"]
move_down = ["key:s", "key:down", "gamepad:left_stick_down", "gamepad:dpad_down"]
accelerate = ["key:left_shift", "gamepad:right_trigger"]
```

| `input_device` | What it does |
|---|---|
| `sdl3_gamepad` | Gamepads through SDL3: Xbox, PlayStation, Switch Pro and most others on Windows, and Bluetooth or USB gamepads on Android (tried with a PS4 controller on a Galaxy A52s). Plugging in and out works while the game runs. |
| `null` | No gamepads. |
| *(not listed)* | The same as `null`. |

## Reading actions

```cpp
void on_update(runtime::App& app, const core::FrameTime& time) override {
    const runtime::InputActions& input = app.input();

    if (input.was_pressed("jump")) {     // This frame only.
        jump();
    }
    if (input.is_down("accelerate")) {   // While held.
        speed += acceleration * time.delta_seconds;
    }

    // -1 to 1: full for keys and the d-pad, partway for a stick pushed partway.
    const float x = input.axis("move_left", "move_right");
    const float y = input.axis("move_down", "move_up");
    position += core::Vec3{x, 0.0f, -y} * walk_speed * time.delta_seconds;
}
```

| Call | Means |
|---|---|
| `is_down(action)` | Any of its bindings is held. An analog binding counts from halfway. |
| `was_pressed(action)` | It went down during this frame. |
| `was_released(action)` | It went up during this frame. |
| `value(action)` | How strongly it is held, from 0 to 1: the largest of its bindings. |
| `axis(negative, positive)` | `value(positive) - value(negative)`. |
| `pointer_position()` | Where the mouse or first finger last was, in pixels. |
| `last_source()` | `KeyboardMouse`, `Touch` or `Gamepad`: what the player last pressed something on. |

Asking about an action that isn't in the configuration is a programming error, caught by an
assertion in debug builds. Every configuration a game runs with, including its test
configurations, needs every action the game asks about.

### Touching things in 3D

To find what is under the finger or the mouse, turn the pointer into a ray from the camera, and ask
which model it meets:

```cpp
if (app.input().was_pressed("touch") && !m_interface.wants_pointer()) {
    const auto pointer = app.input().pointer_position();
    if (const auto ray = runtime::camera_ray(*m_world, app.surface_size(), {pointer.x, pointer.y})) {
        const auto hit = runtime::pick_model(*m_world, *ray, [&](runtime::Entity entity) {
            return m_world->registry().all_of<Card>(entity); // Leave out the scenery.
        });
        if (hit.has_value()) {
            choose(hit->entity);
        }
    }
}
```

`pick_model` needs no physics. It tests the boxes around each model's parts, turned and scaled with
the model, so it suits cards, crates and pieces. For the exact shape of something with a physics
body, pass the same ray to `Physics3D::cast_ray`. An animated model counts as it is at rest
([ADR 0149](../adr/0149-picking-models.md)).

### A mouse that turns the camera

```cpp
app.set_mouse_captured(true);                        // Hides the pointer and keeps it in the window.
const core::Vec2 moved = app.input().mouse_moved();  // Since the last frame: right, and down.
```

`mouse_moved` is in the mouse's own counts, so multiply it by a sensitivity the player can set, and
not by time: a frame twice as long already has twice the movement. It is 0 while the mouse isn't
captured. Let go of it with `set_mouse_captured(false)` when a menu opens. Phones have no mouse, and
there `app.mouse_captured()` stays false.

`FollowCamera` does this for a camera behind a character: see
[Characters and cameras](characters.md) ([ADR 0159](../adr/0159-mouse-capture.md)).

## Bindings

| Binding | Input |
|---|---|
| `key:a` to `key:z`, `key:0` to `key:9`, `key:f1` to `key:f12` | Letters, digits and function keys, by position, so WASD stays in place on any layout |
| `key:space`, `key:enter`, `key:escape`, `key:tab`, `key:backspace`, `key:delete`, `key:home`, `key:end` | |
| `key:left`, `key:right`, `key:up`, `key:down` | Arrow keys |
| `key:left_shift`, `key:right_shift`, `key:left_control`, `key:right_control`, `key:left_alt`, `key:right_alt` | |
| `key:back` | Android's back button or gesture |
| `mouse:left`, `mouse:right`, `mouse:middle` | |
| `touch` | Held while any finger is on the screen |
| `gamepad:south`, `gamepad:east`, `gamepad:west`, `gamepad:north` | Face buttons by position |
| `gamepad:a`, `gamepad:b`, `gamepad:x`, `gamepad:y` | The same, by their Xbox names |
| `gamepad:start`, `gamepad:back`, `gamepad:guide` | Menu / Options / Plus; View / Share / Minus; the logo button |
| `gamepad:left_shoulder`, `gamepad:right_shoulder` | LB and RB, L1 and R1 |
| `gamepad:left_stick_click`, `gamepad:right_stick_click` | Pressing a stick in |
| `gamepad:dpad_up`, `gamepad:dpad_down`, `gamepad:dpad_left`, `gamepad:dpad_right` | |
| `gamepad:left_trigger`, `gamepad:right_trigger` | Analog, 0 to 1 |
| `gamepad:left_stick_up`, `_down`, `_left`, `_right`, and the same for `right_stick_` | A stick pushed one way; analog |

Face buttons by position, south for confirm and east for cancel, is the Xbox and PlayStation
habit. Nintendo's habit is the opposite (east to confirm); a game that wants it can offer a
setting that swaps two bindings.

### Analog inputs, deadzones and thresholds

A stick never rests exactly at its centre, so a small circle around it, the **deadzone**, counts as
not pushed. Past it, the rest of the reach is stretched back to 0 to 1, so the value grows
smoothly from the edge of the deadzone. The deadzone is round, so pushing diagonally counts as soon
as pushing straight does, and a stick pushed fully diagonally gives about 0.71 in each direction,
never more than 1 in total.

An analog binding makes its action **down** from 0.5, and up again only below 0.4, so a stick
resting near halfway doesn't flicker between pressed and released. Use `value()` or `axis()` for
movement, and `was_pressed()` for discrete things such as stepping through a menu with a stick.

Raise `stick_deadzone` if worn gamepads drift: a camera turning on its own, or a character
creeping, is a stick resting outside the deadzone. 0.25 covers most old gamepads.

## Gamepads in detail

Every connected gamepad drives the actions, so a single-player game works with whichever the
player picks up. Games that tell players apart read each gamepad:

```cpp
for (const input_device::GamepadState& pad : app.gamepads()) {
    Player& player = player_for(pad.id);   // The id stays the same while it is connected.
    player.move(pad.axis(input_device::GamepadAxis::LeftX),
                pad.axis(input_device::GamepadAxis::LeftY));
    if (pad.button(input_device::GamepadButton::South)) {
        player.jump();
    }
}
```

These values are raw: no deadzone is applied, so apply one before moving anything with them.

**Rumble:** `app.rumble(pad.id, low, high, milliseconds)` runs the heavy (low-frequency) and light
(high-frequency) motors from 0 to 1, replacing any rumble before. It returns false for a gamepad
without motors. Keep rumbles short and occasional: a hit, a landing, an explosion.

A phone vibrates with another call: see [Phones](#phones-vibration-and-the-systems-bars).

**Button prompts:** `pad.kind` says `Xbox`, `PlayStation`, `NintendoSwitch` or `Other`, and
`input.last_source()` whether the player last used a gamepad, so a game can show "Press A",
"Press ✕" or "Press Space" to match.

**Focus:** while another program has the focus on a PC, the game ignores gamepads, so playing
something else doesn't move it.

## Phones: vibration, and the system's bars

List a `vibration` module for each kind of phone:

```toml
[modules.android]
vibration = ["sdl3_haptic", "null"]

[modules.ios]
vibration = ["core_haptics", "null"]
```

| `vibration` | What it does |
|---|---|
| `sdl3_haptic` | An Android phone's vibrator. The game's APK asks for the `VIBRATE` permission, which Android grants without asking the player. |
| `core_haptics` | An iPhone's Taptic Engine. iPads have none. |
| `null` | Nothing. |
| *(not listed)* | The same as `null`. |

```cpp
app.vibrate(0.6f, 40);   // Strength from 0 to 1, and milliseconds, replacing any before.
```

To shake whatever the player is holding, choose by what they last used:

```cpp
if (app.input().last_source() == runtime::InputActions::Source::Gamepad) {
    for (const input_device::GamepadState& pad : app.gamepads()) {
        app.rumble(pad.id, 0.6f, 0.6f, 40);
    }
} else {
    app.vibrate(0.6f, 40);
}
```

- **Keep it short and rare:** 20 to 80 ms for a hit or a landing. Constant buzzing annoys, and uses
  the battery.
- **Some phones have a single strength** and use it for any, so make weak hits shorter as well. Many
  can't show less than about 20 ms.
- **Let players turn it off.** `app.can_vibrate()` says whether to show the choice. The system's own
  settings win over the game's: with vibration off there, nothing is felt.

**The bars:** `hide_system_bars` hides Android's status and navigation bars, and an iPhone's status
bar, for the whole game. Swiping from the screen's edge shows them for a moment. `app.safe_area()`
still keeps the interface clear of the camera.

```toml
[app]
hide_system_bars = true   # false is the default. Ignored on PC and Mac.
```

## Designing for gamepads

- **Bind every action to a gamepad as well as keys,** including pause (`gamepad:start`) and back
  or cancel (`gamepad:east`). On Steam Deck and TV there may be no keyboard at all.
- **Move with `axis()`,** not `is_down()`, so a stick pushed gently walks slowly.
- **Aim with the cursor.** A game that aims with the pointer can't be played with a stick unless
  something on the screen shows where it aims; turn on the
  [aiming cursor](#aiming-with-a-stick).
- **Mark the focus.** Style `:focus-visible` on buttons and controls, or gamepad players can't see
  where they are; see [Menus with a gamepad](#menus-with-a-gamepad).
- **Test with the gamepad unplugged and plugged in mid-game.** The gamepad list changes between
  frames; ids of gamepads that remain don't.

## Menus with a gamepad

Menus made with the `ui` interface and the `rmlui` module work with a gamepad without code:

| Action | Bound by default to | What it does |
|---|---|---|
| `ui_up`, `ui_down`, `ui_left`, `ui_right` | The d-pad and the left stick | Moves the focus to the nearest element that way. A focused slider moves with left and right instead. Held, it steps again after 0.4 s, then every 0.1 s. |
| `ui_accept` | `gamepad:south` | Clicks the focused element: a button's click, a checkbox's change |
| `ui_back` | `gamepad:east` | Nothing by itself: the game reads it to go back a screen |

While the player last used a gamepad, a menu that is shown gets the focus on its first element,
or on the one marked `autofocus`. With the mouse or touch nothing is focused, until a step or an
arrow key. Keys work as they always did: the arrow keys move the focus, Enter and Space click.

```cpp
void on_update(runtime::App& app, const core::FrameTime& time) override {
    interface.update(app, delta);   // Takes the menu steps.
    if (app.input().was_pressed("ui_back") && screen == Screen::Settings) {
        close_settings();
    }
}
```

What takes the focus is the document's choice, in its style sheet:

```css
/* Where the focus is, when a gamepad or the keys moved it there. A click focuses too, but
   doesn't mark it. */
button:focus-visible { background-color: #ffd75e; color: #1b2333; }
input.range:focus-visible sliderbar { background-color: #ffffff; }

/* A heads-up display's button for touch shouldn't be stepped to mid-game. */
#pause { tab-index: none; }

/* Where a step goes, if the nearest element that way isn't right. */
#play { nav-down: #settings; }
```

Buttons and form controls take the focus; other elements do with `tab-index: auto`. Every one
steps to the nearest in the direction asked, unless the style sheet sets its `nav-up`, `nav-down`,
`nav-left` or `nav-right`, or `nav: vertical` and the like. Buttons added after the document loads,
with `set_text`, don't take the focus unless the style sheet says so.

To bind the menu actions differently, give them in `[input.actions]` like any other; an empty list
leaves one unbound. Leave out keys the interface already reads (the arrows, Enter, Space), or they
would step twice.

```toml
[input.actions]
ui_accept = ["gamepad:east"]    # Nintendo's habit.
ui_back = ["gamepad:south"]
```

A game can also step through menus itself, with `interface.ui().navigate(ui::Navigation::Down)`,
as the `ui` sample's checks do from `[demo] steps`.

The `markup` module doesn't move the focus: with it, `navigate` does nothing.

### Typing with a gamepad

`ui_accept` on a text field opens a keyboard on the screen: the phone's or tablet's, or else the
engine's own, which the player steps through like any menu. `ui_back` puts it away, as do its Done
and Close keys. The field needs an `id`, and the game the engine's menu assets:

```cmake
dream_add_game(my_game ... ASSETS assets "${DREAM_SETTINGS_MENU_ASSETS}")
```

While the player types, the keys and `ui_back` aren't the game's:

```cpp
interface.update(app, delta);
if (!interface.is_typing() && app.input().was_pressed("ui_back")) {
    close_settings();
}
```

The `text_fields` sample shows it, and
[ADR 0104](../adr/0104-on-screen-keyboards.md) how to use the engine's keyboard for every field, or
one with another alphabet.

## Aiming with a stick

Games that aim with the pointer, reading `pointer_position()` when the player clicks or taps, can
be aimed with a stick through the engine's aiming cursor
([ADR 0075](../adr/0075-aiming-cursor.md)). While it is on, either stick moves the pointer, and
`UserInterface` draws a reticle there while the player last used a gamepad. Bind a gamepad button
to the action that aims:

```toml
[input.actions]
throw = ["mouse:left", "touch", "gamepad:right_trigger", "gamepad:south"]

[input.cursor]
enabled = true      # On as the game starts. Off unless set.
speed = 1.0         # Screen heights a second, with the stick pushed all the way.
```

The game reads where to aim as it did before:

```cpp
if (app.input().was_pressed("throw") && !interface.wants_pointer()) {
    const auto pointer = app.input().pointer_position();
    throw_at_pixel(app.surface_size(), {pointer.x, pointer.y});
}
```

The stick moves slowly pushed a little, for aiming finely, and crosses the screen's height in a
second, at a speed of 1, pushed all the way. The cursor starts in the middle of the screen, and
goes on from wherever the mouse or a finger leaves the pointer; `set_pointer_position` puts it
somewhere, such as back in the middle as a level starts. The mouse and touch work as before, and
hide the reticle until the gamepad is used again.

The left stick also steps through menus, so while the cursor is on, `UserInterface` takes no menu
steps. A game with menus turns it on while the player aims and off while a menu is shown:

```cpp
void on_update(runtime::App& app, const core::FrameTime& time) override {
    app.input().set_cursor_enabled(screen == Screen::Playing);
    interface.update(app, delta);
}
```

The cursor's moves reach the interface as the mouse's do, so `wants_pointer()` is true while the
reticle is over a button, as for the mouse. The cursor's actions are `cursor_left`,
`cursor_right`, `cursor_up` and `cursor_down`, on both sticks unless the project binds them itself.
Toppler aims this way: the right trigger or the south button throws.

## Letting players rebind

Players can change their bindings in a controls screen; their changes are kept in
`user:/input_bindings.toml` and read over the configuration's each time the game starts
([ADR 0074](../adr/0074-rebinding-actions.md)). The configuration stays the defaults.

```cpp
runtime::InputActions& input = app.input();

std::vector<std::string> jump = input.bindings("jump");   // {"key:space", "gamepad:south"}
jump[0] = "key:k";
if (input.set_bindings("jump", jump).has_value()) {      // Fails for unknown bindings.
    (void)app.save_bindings();                            // Keeps what differs from the config.
}
input.reset_bindings();                                   // All back to the configuration.
```

To bind what the player presses next, wait for them to let go of what they pressed to start,
then take the first press of the kind the cell is for:

```cpp
if (!capture.released) {
    capture.released = !input.any_down();
} else if (const auto binding = input.pressed_binding("gamepad:")) {
    bind(capture.action, *binding);                       // Such as "gamepad:west".
} else if (input.pressed_binding().has_value()) {
    cancel();                                             // A key: not for this cell.
}
```

While catching a press, call `interface.set_input_enabled(false)` on the game's `UserInterface`,
so pressing the d-pad to bind it doesn't move the menu's focus too, and turn it back on after.

Show bindings with `runtime::binding_label(binding, kind)`: `"Space"`, `"Left stick up"`, and face
buttons as the gamepad's family labels them, `"A"`, `"Cross"` or `"B"` for `gamepad:south`. Take
the kind from `app.gamepads()`.

Some care a controls screen needs:

- **Conflicts:** decide what happens when the new input is already another action's. The `ui`
  sample swaps the two actions' bindings.
- **Keys menus read themselves:** leave Enter, Space and the arrow keys out of the menu actions,
  since menus read them as keys already (see [Menus with a gamepad](#menus-with-a-gamepad)).
- **A way out:** let the player cancel, and reset to the defaults, in case they bind away the
  button that would take them back.
- **Updates:** a saved action the game no longer has, or a binding it no longer knows, is skipped
  with a warning as the game starts, so old saves don't stop it.

The `ui` sample's Settings, Controls screen does all of this.

## Testing

Test configurations list `input_device = ["null"]`, so a gamepad on the desk can't change an
unattended check. Unit tests feed `InputActions::apply` gamepad states directly, and the
`sdl3_gamepad` module's tests use SDL's virtual gamepads, which go through the same code in SDL as
real ones.

To see what a binding does, run [samples/input](../../samples/input): its panel shows each action's
strength as `value()` gives it, highlights it while `is_down()`, and names what `last_source()`
says was last used. Push a stick part way, or pull a trigger slowly, to see the deadzones at work.

## Limits

- Menus step with a gamepad only with the `rmlui` module, and so does typing with one.
- No gyroscopes, touchpads, lights or adaptive triggers.
- A phone vibrates at one strength for a length: no patterns.
- The bars are hidden for the whole game or not at all.
