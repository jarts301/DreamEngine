# 0104. On-screen keyboards for text fields

- Status: Accepted
- Date: 2026-12-12

## Context

Documents have text fields, and giving one the focus already turned text input on, so a phone showed
its keyboard. It wasn't enough to type a name with:

- the keyboard covered any field in the lower part of the screen;
- it was the same for a name, an e-mail address, a number and a password;
- Enter and putting the keyboard away left the field with the focus, so touching it again didn't
  bring the keyboard back;
- a player with a gamepad, on a PC or a Steam Deck, had no keyboard at all.

## Decision

**The platform is told which field is typed in.** `Platform::set_text_input` takes a `TextInput`
instead of on or off: the field's place on the surface, what it holds, whether it has several
lines, and a number that tells fields apart.

- `sdl3` gives Android and iOS the place, and they slide the whole picture up to keep the field in
  sight, as they do for other apps. Games aren't laid out again, and nothing has to be told how tall
  the keyboard is.
- The keys suit the field: `type="password"`, and `inputmode="email"` or `"numeric"` as in HTML.
- Moving to another field while the keyboard shows keeps it on screen. SDL would hide it and show
  it again, so `DreamActivity` tells Android itself.
- `TextInputClosed` is a new event: the player put the keyboard away.

**`UserInterface` follows the field.** The `ui` interface gains three optional capabilities,
`text_field()`, `focus()` and `clear_focus()`, which `rmlui` and `markup` have.

- Enter on a phone, Escape, Back, putting the keyboard away, or leaving the app takes the focus from
  the field.
- Enter in a field of one line is a `Submit` event in both modules. `rmlui` gave a `Change` before.
- With a gamepad on a phone, stepping over a field no longer opens the keyboard: accepting it does.
- `is_typing()` says whether the game's keys belong to a field, so Escape or `ui_back` don't also
  leave the screen.

**The engine has a keyboard of its own,** `OnScreenKeyboard`, where the system has none. A gamepad
opens it by accepting a text field.

- It is a document like the settings menu's, shipped beside it in `DREAM_SETTINGS_MENU_ASSETS`, so
  it works with any `ui` module and follows the game's language.
- It types into the field itself, so limits such as `maxlength` hold and the game hears the same
  events as from a real keyboard, which keeps working beside it.
- It has letters, digits, symbols and the accents of western and Polish text. Each key's `value`
  says what it types, so a game can ship a copy with another alphabet.
- It shows at the bottom, or at the top for a field in the lower half.

```toml
[on_screen_keyboard]
use = "auto"                             # "always" for every field, phones too, or "never".
document = "assets:/ui/my_keyboard.rml"  # The engine's if absent.
```

The new `text_fields` sample has a field of each kind, one at the bottom of the screen, and a button
that shows the engine's keyboard for all of them. Its checks type a name with it open.

## Consequences

- A game with text fields needs no code for phones. For gamepads it needs the engine's menu assets;
  without them it logs a warning and the fields can't be typed in with a gamepad, as before.
- A `platform` module of a game's own has to take the new parameter.
- A game that read Enter in an `rmlui` field from its `Change` event reads `Submit` now.
- The picture slides rather than being laid out again, so what is above the field may leave the
  screen while typing.
- `markup` has no focus but its text fields', so a gamepad can't reach a field there
  ([ADR 0073](0073-menu-focus-navigation.md)), and the engine's keyboard is for pointers with it.
- Holding Backspace on a real keyboard still deletes one character, as platforms don't report
  repeated keys.
- Text that the keyboard is still composing, as for Japanese, is typed as it comes.
