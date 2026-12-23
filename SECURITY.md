# Security policy

## Reporting a vulnerability

Please report security problems in private: on this repository's
[Security tab](https://github.com/jarts301/DreamEngine/security), choose **Report a vulnerability**.
Only the maintainer and you can see the report. Don't open a public issue or pull request for it, so
that games can be fixed before others learn of it.

If the button isn't there, open an issue that only asks for a private way to get in touch, without
any details.

A useful report says:

- the engine's version, which `dream version` prints, or the commit;
- the platform, and the modules the game uses;
- how to make it happen: the file, message or steps, and what they lead to.

Fixes are published in a release, with your name in its notes if you want it there.

## Versions that get fixes

Only the newest stable release, on the
[Releases page](https://github.com/jarts301/DreamEngine/releases). Fixes go into `main`, are in a beta
first, and then in the next stable release. A game gets them when it is built again with it.

## What to report here

- The engine: its modules, runtime, tools and release files.
- What it gives for playing online: the relay, the server container, and the Nakama module in
  `tools/online`.
- A library's vulnerability that affects the engine through how it uses or patches the library.

Report a problem in a library itself to its authors, and one in a game to the game's makers. Each
release lists its libraries ([ADR 0145](docs/adr/0145-libraries-of-each-release.md)), and published
vulnerabilities in them are looked for every day ([ADR 0141](docs/adr/0141-checking-libraries.md)).

How games are protected from the players in them is in the guide
[Security: trusting no player](docs/guides/security.md).
