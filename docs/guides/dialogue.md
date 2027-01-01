# Conversations

People who talk, a player who answers, and a game that remembers what was said. You write it in a text file, in
[Ink](https://www.inklestudios.com/ink/), a free language for interactive stories, and the game shows it.

`samples/dialogue` has a small one to try.

## Turning it on

```toml
[modules.windows]
dialogue = ["ink", "null"]
```

A game made before this needs the two tools that compile stories: run `dream update` in its folder, which adds them to
its `vcpkg.json`.

Put stories anywhere in your assets, such as `assets/dialogue/house.ink`. The build compiles each, and says the file and
line of any mistake. A file whose name begins with `_` is only for others to `INCLUDE`.

## Writing

```ink
VAR met = false
VAR coins = 3
EXTERNAL give(what)

-> DONE

=== guard ===
{met: Guard: You again. | Guard: Who are you?}
~ met = true
* [Ask about the door]
    Guard: Nobody has opened it in years.
    -> guard
+ {coins > 0} [Pay]
    ~ coins = coins - 1
    ~ give("key")
    Guard: I saw nothing.
    -> DONE
+ [Leave]
    -> DONE
```

- `=== guard ===` is a place to begin a conversation at.
- `*` is a choice that can be made once, and `+` one that stays. What is in `[ ]` shows only in the choice.
- `{ }` shows something only when it is so, and `~` changes a variable or calls the game.
- **Begin the file with `-> DONE`**, so that what is before the first place says nothing.

inkle's [manual](https://github.com/inkle/ink/blob/master/Documentation/WritingWithInk.md) explains the rest, and their
editor, [Inky](https://github.com/inkle/inky), plays a story as you write it. To try one there that calls the game,
give each function a stand-in, as `samples/dialogue` does.

**Who speaks.** `Guard: Who are you?` is said by "Guard". A tag says so too: `Who are you? # speaker: guard`.

**Notes for the game.** What follows a `#` is a tag, which players don't see: `# voice: guard_1` or `# mood: angry`.

## Showing it

```cpp
// on_start
m_talk.initialize(app, &m_text);   // m_text is a Localization, or leave it out.
m_talk.open("assets:/dialogue/house.ink");
m_talk.set_function("give", [this](std::span<const dialogue::Value> what) {
    give(std::get<std::string>(what[0]));
    return dialogue::Value{true};
});

// The player talks to the guard, as an Interactable tells.
m_talk.start("guard");

// on_update
m_talk.update(seconds);
if (m_talk.is_talking()) {
    // m_talk.line().speaker, m_talk.shown(), and m_talk.choices() once the line has all come.
    if (input.was_pressed("go_on")) {
        m_talk.advance();
    }
}
```

`choose(index)` takes a choice. `line().tag("voice")` gives what a tag says, such as which sound to play.
`speaker_id` is the speaker's name as the story has it, in every language, such as to find their picture. Letters come at
45 a second: `set_options({.letters_per_second = 0.0f})` shows lines at once.

The game can read and change the story's variables: `m_talk.is_set("met")`, `m_talk.set("coins", std::int64_t{5})`.

To have people move, and the camera cut between them, as they speak, see [Cinematics](cinematics.md).

## Translating

Write the story in one language, and give each line and choice a name with `id:`

```ink
Guard: You have {coins} coins. # id: guard_coins
* [Leave # id: leave]
```

The other languages' files ([localization](../adr/0098-localization.md)) have a message for each:

```po
msgid "guard_coins"
msgstr "Tienes {coins} monedas."

msgid "Guard"
msgstr "Guardia"
```

`{coins}` is the story's variable. A message has only what is said, without the speaker, whose name is a message by
itself. What isn't translated shows as the story has it. When a line has parts that change, as `{met: ... | ...}` has, give
each part an `id:` of its own.

## Saving

```cpp
if (const auto saved = m_talk.save()) { ... }   // Bytes, for the game's save.
m_talk.load(bytes);
```

Save between conversations: in the middle of one it fails. A save still loads after an update of the game adds lines,
places or variables to the story. Don't rename places and variables that players' saves have.

## When something is wrong

- **The build stops at a story:** the message has the file and line.
- **A conversation ends suddenly:** the log says why. Most often the story calls a function that the game didn't set.
  The story's variables are then as they were before that conversation.
- **The game hangs as a line is due:** the story goes around in a circle without saying anything.

[ADR 0196](../adr/0196-dialogue.md) records the design.
