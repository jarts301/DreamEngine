# 0141. Libraries checked for published vulnerabilities and for their licenses

- Status: Accepted
- Date: 2026-12-22

## Context

The engine is built with about forty libraries, and runs beside Nakama, PostgreSQL and Caddy online.
Published vulnerabilities in four of them were found by hand
([ADR 0139](0139-secrets-and-untrusted-sizes.md)), and nothing would have told of the next. Their
licenses were read when each was added ([ADR 0022](0022-licenses-and-frozen-libraries.md)), but not
those of the libraries they bring, nor again when one moved.

GitHub's Dependabot doesn't read vcpkg's ports, and names in vulnerability databases seldom match
theirs.

## Decision

`tools/check_dependencies.py` lists every library that `vcpkg.json` and `tools/server/vcpkg.json`
bring on any platform, from the overlay ports and vcpkg's own at the pinned baseline, without
building anything. `tools/dependencies.toml` holds what vcpkg doesn't say. It makes two checks:

- **Vulnerabilities**: it asks [OSV](https://osv.dev) about each library by its repository and tag, or
  its commit, as the port downloads it. Gradle, the Android Gradle plugin, Nakama, PostgreSQL and Caddy are
  asked about too, at the versions in the repository's files. One that can't hurt a game, or that a
  patch of ours fixes, is **answered** in `tools/dependencies.toml` with its reason, for that version
  only: moving the library asks again. Each run first asks about versions known to be vulnerable, so
  a database that stops answering doesn't look like good news.
  The **actions** that the workflows use, the engine's and those `dream new` gives a game, are asked
  about too, by the version beside each and by its commit. GitHub's own alerts skip actions named by
  their commit, as these are ([ADR 0140](0140-workflow-safety.md)). OSV finds nothing when asked about
  a version of an action, so the script asks for all of its vulnerabilities and compares the versions
  itself.
- **Licenses**: each library's must be one ADR 0022 allows. Where vcpkg doesn't say it, a person reads
  it and writes it down with the version, and the check fails when the version changes.

They run at different times:

- `known-vulnerabilities.yml` runs **every day**, and on pull requests that change the libraries or the workflows. It
  isn't required to merge, so a vulnerability published today doesn't stop other work. When it
  fails, GitHub writes to the maintainer. Its log is public, so it says how many, and the script says
  which when run on a PC.
- CI checks the **licenses on every pull request**, since they change only when the repository does.
  "CI passed" needs it.

The first runs led to these changes:

- **`ktx` leaves out `etcdec`**, whose license, Ericsson's, isn't open source nor one ADR 0022 allows.
  Only libktx's own upload to OpenGL used it, which the engine doesn't call.
- **Caddy**, in front of Nakama in `tools/online/production`, goes from 2.10 to 2.11.9.
- **Gradle** goes from 8.11.1 to 8.14.4.

Rejected: a scanner such as Trivy or OSV-Scanner, which read lock files that vcpkg doesn't have; and
opening an issue for each vulnerability, which would tell everyone before it is fixed.

`SECURITY.md` says how to report a vulnerability in private, and which versions get fixes.

## Consequences

- A library that moves can fail CI until somebody reads its license again.
- What a library carries inside it, such as Basis Universal in `ktx` or the code in Slang's release,
  is asked about only under the library's own name.
- What an action downloads while it runs isn't asked about.
- The containers' own systems, Alpine and Ubuntu, aren't asked about: pull their images again to
  update them.
- A vulnerability that nobody has published, or that OSV hasn't tied to a repository, isn't found.
