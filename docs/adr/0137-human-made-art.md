# 0137. Art is made by people, and AI-written text is a marked placeholder

## Context

AI assistants write much of the engine's code and can also make pictures, models and sounds, or
scripts that make them. The engine and the games made with it are meant to have art by people.

## Decision

The rule holds for the engine, its samples, its editor, its game template and every game made with
`dream new`, from 2026-12-21 on.

### Art comes from a person

Models, textures, images, sprites, icons, animations, fonts, music, sounds, voices, video and store
pictures are provided by a person. AI doesn't make them: not with a generator, not as a file it
writes, and not through a script it writes to draw or synthesize them. It doesn't pick them from a
library or a website either, unless a person chose them.

When work needs art that isn't there, whoever is doing it asks a person for it, saying what is
needed: what it is for, the format, the size and the length. Until it comes, the rest of the work
goes on without it, and what is missing is written down in the roadmap or the pull request. A
stand-in made by AI is not an option, even a temporary one.

Building, converting and using art a person made is not making art: resizing an icon, cooking a
texture, packing an atlas, or making levels of detail. Nor are these art:
- code, shaders, scene files and settings, such as a light, a particle effect's numbers or a level's
  layout, which use the art;
- plain shapes that code draws, for debugging or in a test;
- what the engine draws, such as a screenshot test's reference.

### Text may start as a marked placeholder

Text that players read may be written by AI for the time being: a story, dialogue, names,
descriptions, help, translations and store listings. It must say so where it is, by starting with
`[PH]`, which stands for placeholder:

```
[PH] The valley has been quiet since the towers fell.
```

The mark shows on the screen, so nobody mistakes it for finished text, and a search for it lists
what is left. A person replaces the text with their own, and the mark goes with it. A game isn't
released to the public with the mark in it.

Documentation, code comments, logs, commit messages and pull requests aren't text for players.

### What was there before

Made by scripts before this rule: the art of the samples and of the game template, by
`tools/make_*.py`. It stays, so the samples and tests keep working, until a person provides its
replacement. Those scripts get no new art. Each new game starts with the template's crate and
ground, which it replaces before its release.

Text for players from before the rule stays unmarked, such as the settings menu's.

## Rejected

- **AI art as a placeholder**, as text has: a temporary picture tends to stay, and a mark can't be
  put on a sound or a model as plainly as on a sentence.
- **A check in the build**: a file doesn't say who made it. The rule is kept by who does the work,
  and by the review of each pull request.

## Consequences

- Features and games that need art wait for a person at that step, so plans name the art early.
- `CLAUDE.md`, in this repository and in each new game, tells AI assistants the rule. Games made
  before it add the file by hand.

## Addendum (2026-12-23): the mark is shorter

The mark was `[PLACEHOLDER]` until this date, and is now `[PH]`, because the long one made the
text around it too long. Only the mark changed, not the rule. Text with the old mark gets the new
one, and is still a placeholder until a person replaces it. Games made with the old mark change it
in their `CLAUDE.md`, their `README.md` and their text by hand.
