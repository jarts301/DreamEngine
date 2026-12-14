# 0111. The Apache License 2.0, and a contributor license agreement

- Status: Replaced by [ADR 0112](0112-back-to-mit.md)
- Date: 2026-12-14

## Context

The engine was released under the MIT License, which says nothing about patents or names, and
nothing said under what terms outside contributions would come in. With SDK releases now
published from every merge ([ADR 0110](0110-sdk-releases-from-every-merge.md)), the engine is
about to have users, and perhaps contributors. Two things should be settled before then:

- **The name.** No license protects a name; only a trademark does. But a license that grants no
  right to it leaves no room to argue that it does.
- **Future terms.** The maintainer may want to earn from the engine later: paid services, closed
  add-ons such as console ports, or a commercial license beside the open one. Offering the engine
  under other terms needs the right to relicense every line of it. Without an agreement, each
  contributor's code would stay under the terms it came in with.

## Decision

1. **The engine is licensed under the Apache License 2.0**, from the first release after this
   change, `0.3.0-beta.2`. It stays permissive, so games may be closed-source and commercial, and
   it adds an explicit patent grant and, in its section 6, grants no right to the licensor's
   trade names or trademarks.
2. **`NOTICE`** holds the engine's copyright notice. The SDK installs it beside `LICENSE`, and a
   game that ships the engine keeps its text, as it does the notices of its third-party libraries.
3. **Every contributor signs `CLA.md` once.** They keep their copyright, and give the maintainer a
   copyright and patent license to their contributions, with the right to sublicense them under
   any terms, open-source or proprietary. `.github/workflows/cla.yml` runs
   [contributor-assistant/github-action](https://github.com/contributor-assistant/github-action):
   it comments on a pull request whose authors haven't signed, records a signature when they
   comment the sentence it gives, and fails its "CLA" check until all have. Signatures are kept in
   `signatures/cla.json` on the `cla-signatures` branch, which no ruleset covers. The maintainer
   and bots are allowlisted.

## Consequences

- Versions up to `0.3.0-beta.1` stay available under the MIT License to whoever received them:
  a license can't be taken back. `0.3.0` is promoted from `0.3.0-beta.2` or later, so the first
  stable is Apache 2.0.
- The engine's own dependencies keep their licenses (ADR 0022). Apache 2.0 is compatible with all
  of them.
- Games gain one duty: keeping `NOTICE`'s text with their other notices.
- A contributor who won't sign can't have code merged. The CLA is a hurdle for drive-by fixes, the
  usual cost of keeping the option to relicense.
- The workflow runs from `pull_request_target`, with a token that can write, as `main` has it; it
  never checks out a pull request's code.
- To make the "CLA" check required, add it to the "Main branch rules" ruleset beside the others.
- Neither the license nor the CLA protects the name "DreamEngine"; that needs a trademark search
  and registration. Both were written without a lawyer and should be reviewed by one before the
  engine is offered under other terms.
