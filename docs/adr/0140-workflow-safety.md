# 0140. Workflows that run only the code they name

- Status: Accepted
- Date: 2026-12-22

## Context

The workflows that test the engine and publish its SDK ran other people's code by names that can
move: actions by a version's tag, such as `@v5`, whose owner, or whoever takes their account, can
point it at other code; the NDK and Ninja without a checksum. `ilammy/msvc-dev-cmd`, unmaintained since
January 2024, ran in the job that builds and attests the SDK. Every checkout left the workflow's
token in the runner's folder. Each game's workflow, from `dream new`, did the same on its makers' own
machine, with the right to write to the repository in every job.

Nothing checked the workflows or the shell scripts, and the repository's caches had passed GitHub's
10 GB, so builds could start without vcpkg's libraries.

## Decision

- **Every action is named by its commit**, with its version in a comment. Dependabot opens one pull
  request a month that moves them all, a week or more after each release. The versions didn't change.
- **Every download is checked by its SHA-256**: the NDK, Ninja, ccache, the checkers below, and Gradle, by its
  wrapper, for games too. In a workflow, a version and its checksum are changed together, by hand.
- **A checkout doesn't keep the token**, except in `promote.yml`, which pushes tags. Each workflow
  says which rights it has; in a game's, only the job that publishes can write.
- **The compiler is set up by our own action**, `msvc-environment`, a few lines that run Visual
  Studio's `vcvars64.bat`. It is in the game template, and the engine's workflows use that copy.
- **CI checks the workflows and scripts** in a job of its own, beside the others: actionlint, with
  ShellCheck for the scripts inside the workflows; zizmor, for ways to attack them, from medium
  severity up; and ShellCheck for every shell script. "CI passed" needs it. zizmor runs offline, so
  a pull request passes or fails by what it changes and not by the day.
- **`trim-caches.yml` removes a pull request's caches when it closes**, which nothing else can read,
  and all but the newest cache of each kind on each branch. Pull requests still save theirs, so a
  second push to one that changes a library doesn't build it again.
- **A run that couldn't build every library saves what it has under a name of its own.** GitHub never
  writes a cache again, so under the libraries' own name a part of them would be all that later runs
  got, and each would ask again for the download that failed.
- **A download that fails is tried again**, up to three more times over about three minutes, by
  `tools/retry.py`, and in a server's container build too; `curl` and `apt-get` try again by
  themselves. CMake's configuration, in which vcpkg downloads and builds the libraries, runs again
  only when its output has a failed download. Tests are never run again, since one that fails
  sometimes would pass, and neither is a download that isn't the file expected.

Rejected: publishing a game's release with `gh` instead of an action, which would ask for one more
program on the makers' machine (ADR [0048](0048-release-pipeline.md)).

## Consequences

- An action or a download that changes under its name stops the run instead of running.
- vcpkg itself was already named by its commit, and checks what it downloads.
- Dependabot doesn't move the NDK, Ninja, ccache, Gradle, the checkers or `@sentry/cli`.
- A game made before this keeps its workflow: its makers can copy `.github/` from a new project of
  `dream new`.
- As with every change to a workflow file, a beta made before this can't be tagged by Promote alone
  after it (ADR [0110](0110-sdk-releases-from-every-merge.md)).
