# 0112. Back to the MIT License, without a contributor license agreement

- Status: Accepted
- Date: 2026-12-14
- Replaces: [ADR 0111](0111-apache-license-and-a-cla.md)

## Context

[ADR 0111](0111-apache-license-and-a-cla.md) moved the engine to the Apache License 2.0 and asked
contributors to sign a CLA, to keep the option of offering the engine under other terms. Its check
never ran: GitHub blocks `pull_request_target` on public repositories unless an Actions policy
allows it. Only `0.3.0-beta.2` was released under Apache 2.0.

The goals are simpler than that ADR assumed:

- **Making games** with the engine, in private repositories. Any permissive license allows that,
  and so does owning the code.
- **No trouble for people who use the engine.** MIT is the license everyone knows; it asks only
  that the copyright notice stays with the code, and adds no `NOTICE` file for games to carry.
- **Paid add-ons later**, such as console ports or services. They are separate code the
  maintainer writes and owns, so they can have any terms, whatever the engine's license.
  Contributions that come in under MIT may be used in them too, keeping their notice, so no CLA is
  needed for that.

## Decision

1. **The engine is licensed under the MIT License again**, from `0.3.0-beta.3`, the release this
   change makes. `0.3.0` is promoted from that beta or a later one.
2. **No CLA.** `CLA.md`, `.github/workflows/cla.yml` and the `cla-signatures` branch are removed.
   Contributions are accepted under the MIT License, as the code they change is.
3. `NOTICE` is removed; the copyright notice is in `LICENSE`.

## Consequences

- `0.3.0-beta.2` stays available under Apache 2.0 to whoever received it, until promoting `0.3.0`
  deletes it from the Releases page.
- Changing the engine's license later would need every contributor's consent for their code. With
  paid work kept in separate add-ons, that is not expected to be needed.
- The license protects no name: keeping "DreamEngine" for this engine alone needs a trademark.
