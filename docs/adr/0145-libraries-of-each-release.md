# 0145. A list of its libraries in every release

- Status: Accepted
- Date: 2026-12-22

## Context

A workflow asks every day whether a library of `main` has a published vulnerability
([ADR 0141](0141-checking-libraries.md)). Games aren't made with `main` but with a release, often one
from months ago. Whether that one has a vulnerable library could only be told by checking out its
commit, and by knowing which patches it had.

## Decision

Every release has a file `DreamEngine-<version>-libraries.cdx.json`, and the SDK has the same one in
its folder, as `libraries.cdx.json`. It is a software bill of materials in
[CycloneDX](https://cyclonedx.org) 1.6, which vulnerability scanners read. For each library it says:

- its version, its license, and where its code comes from, down to the tag or commit;
- the patches this repository adds to it, by their addresses at the release's commit;
- the platforms it is built for, or that it only runs on the computers that build games. What only
  runs beside a game, such as Nakama, is listed too, as not part of one;
- the vulnerabilities published for it that don't affect that release, with the reason, from
  `tools/dependencies.toml`. An older release may not have the patch that makes a newer one safe, so
  each keeps its own answers.

`tools/check_dependencies.py write-list` makes it from what ADR 0141's checks read, so the two can't
disagree. The same commit and version always give the same file. The release workflow writes it, and
the build's attestation and `SHA256SUMS` cover it. CI writes one on every pull request, so that a
release doesn't fail for it after a long build. A promoted release has its beta's list, as it has its
beta's SDK.

`python tools/check_dependencies.py vulnerabilities --release <file>` asks [OSV](https://osv.dev),
today, about the libraries of the release that the file is from, with that release's own answers.

Rejected: the lists vcpkg writes, one for each library and platform, which don't have the licenses a
person read, our reasons, or what isn't a port; and a scanner that looks for libraries in the finished
files, which finds few of those linked into a program.

## Consequences

- A game has the libraries of its SDK's list, and maybe fewer: it is built only with the modules it
  chooses ([ADR 0006](0006-module-system.md)). Libraries that a game adds itself aren't there.
- The list doesn't say which library brings which. All are given as the engine's own.
- What a library carries inside it isn't listed apart, as ADR 0141 says.
- 0.5.1 and the releases before it have no list, and came before ADR 0141's checks, so nothing
  answers for them: a game made with one should move to a newer release.
