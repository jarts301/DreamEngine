# 0196. Conversations, written in Ink

- Status: Accepted
- Date: 2027-01-01

## Context

People in a game talk, the player answers, and what was said changes what comes later. Written as code or as tables of
lines, such conversations are slow to write and hard to read, and only a programmer can change them. A writer needs a
file they can read as a script and try without the game.

[Ink](https://github.com/inkle/ink) is such a language: inkle made it for their own games, and it has an editor of its
own, [Inky](https://github.com/inkle/inky), and a manual. It is free, under the MIT license.

## Decision

**An interface, `dialogue`, runs a story.** It begins at a place the writer named, gives lines one by one, each with
the tags the writer put beside it, and then the choices. It keeps the story's variables and what was said, and saves
them. A story can call functions of the game, such as `give("key")`. How a story is written is the module's own.

- `ink` plays Ink, with [inkcpp](https://github.com/JBenda/inkcpp) (MIT).
- `null` has nobody say anything: every conversation is over as it begins.

**The build compiles the stories.** A game that lists `ink` has each `.ink` file in its assets made into a `.inkb`
file, which ships in its place. inkle's own compiler, `inklecate`, checks it, so a mistake fails the build with its
file and line. Then inkcpp's tool makes the file that the game reads. Both run on the build machine only. vcpkg has
neither, so the engine has ports of them: inkcpp from its source, and `inklecate` as inkle builds it, each checked
against a hash.

**The runtime's `Conversation` makes them a game's.** It says who speaks, has the letters come with time, and puts
lines in the player's language: a line with a tag `id: who` is shown as the localization's message `who`, with the
story's variables in the place of `{name}`. A line without a translation shows the story's own text.

**A mistake in a story never ends the game.** inkcpp reports one with an exception, which the engine is built without.
The code that calls it is a small library of its own, built with exceptions, and none leaves it. What fails goes to
the log, the conversation ends, and the story is as it was before that conversation.

**Saves are made between conversations.** Then they still fit after an update adds to the story: variables keep their
values, and new ones have their first. In the middle of one, a save would fit only the very same story.

## Alternatives

- **A format of our own,** in TOML. Small, and with no library to depend on. But writers would have no editor or manual,
  and it would soon need conditions, loops and variables: a language, made worse.
- **[Yarn Spinner](https://github.com/YarnSpinnerTool/YarnSpinner).** As good for writers, and with translation built in.
  What runs it is in C#, for Unity and Godot. The C++ one is for Unreal.
- **Reading `inklecate`'s own JSON in the game,** with code of ours. No second tool, but thousands of lines to write and to
  keep in step with Ink.
- **inkcpp's last release.** It lacks many fixes made since, and can't read a save once the story has changed. The port
  takes the main branch at a fixed commit.

## Consequences

- Building the engine downloads `inklecate`, 27 to 57 MB, once.
- Stories compile on Windows, Linux and Macs with x64 processors, and on Apple silicon. inkle builds no `inklecate` for
  Linux on ARM.
- A story that goes around forever without a line hangs the game, as it does in Inky.
- inkcpp is made by a few people. If it is given up, another module can play the same files the writers wrote.
- Translators get the lines from the `.ink` files by hand for now. A tool that lists every `id:` and its text would help
  once a game has many.
