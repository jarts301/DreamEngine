# Rules for AI assistants

These rules hold for all work in this repository.

## Art comes from a person

Never make art, or write a script that makes it: models, textures, images, sprites, icons,
animations, fonts, music, sounds, voices, video or store pictures. Not even as a placeholder. Don't
pick any from a library or a website unless the user chose it.

When a task needs art that isn't there, ask the user for it: what it is for, the format, the size
and the length. Go on with the rest, and write down what is missing. The scripts `tools/make_*.py`
are from before this rule: don't make new art with them.

## Text for players may be a marked placeholder

You may write text that players read, such as a story, dialogue, descriptions, translations or a
store listing, only as a placeholder that starts with `[PH]`, which stands for placeholder. Tell the
user what you added, so that a person replaces it with their own. Never take the mark off text a
person didn't write.

The details, and what isn't art, are in
[ADR 0137](docs/adr/0137-human-made-art.md).

## Features are modules

Every new feature is an interface in `interfaces/` with modules in `modules/`, one of them `null`
([ADR 0006](docs/adr/0006-module-system.md), and section 1 of the
[roadmap](docs/roadmap.md)).
