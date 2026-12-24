# 0110. SDK releases from every merge: betas numbered by label, stables promoted by hand

- Status: Accepted
- Date: 2026-12-14
- Replaces: the engine's tag-pushed release in [ADR 0048](0048-release-pipeline.md); games' releases
  stay as ADR 0048 has them

## Context

[ADR 0048](0048-release-pipeline.md) released the engine when a tag `engine-v<version>` was pushed
by hand, after raising the version in `CMakeLists.txt`, and published a draft to publish by hand.
Nothing said what kind of change a pull request was, so nothing could number it, and in practice
the SDK was built on a PC and copied into `DevTools`: games couldn't name the SDK version they were
built with, or download it. [The release plan](../release-plan.md) sets out the goal: every merge
makes a version by itself, and a stable release is one click on a beta that passed its checks.
Its steps 1 to 3 made CI run on every pull request, the four `release:` labels and the rulesets
that require them, and `tools/release_version.py`.

## Decision

### Every merge makes a beta

`.github/workflows/release.yml` runs on every push to `main` and `release/*`, which the rulesets
allow only as a squash-merged pull request:

1. **It reads the labels** of the pull requests merged since the newest `engine-v` tag the commit
   holds. When several merges arrive while a release builds, GitHub keeps only the newest waiting
   run, so its beta holds them all, and the strongest label counts: breaking, feature, fix, none.
   If every one is `release: none`, or the commit is already released, it stops.
2. **`tools/release_version.py` numbers it**: the line in `CMakeLists.txt`, such as `0.3.0`, until
   it is released, then one patch past the newest stable in it; the beta is one past the newest of
   that number: `engine-v0.3.0-beta.2`.
3. **It builds and tests the Windows release at that version**, with `DREAM_RELEASE_VERSION`, which
   the engine, `dream version` and the installed SDK report, and checks that the SDK says so.
4. **Only then does it tag the merge and publish a pre-release** with
   `DreamEngine-<version>-sdk-windows.zip`, the tools' symbols, `SHA256SUMS`, the list of its
   libraries ([ADR 0145](0145-libraries-of-each-release.md)), and notes that
   `.github/release.yml` sorts by label. A build provenance attestation from
   [actions/attest-build-provenance](https://github.com/actions/attest-build-provenance) lets
   anyone check with `gh attestation verify` that a file was built by this workflow from that
   commit.

Tags made with the workflow's own token start no other workflow, so one workflow does it all in
order, and a failed build leaves no tag. Started from the Actions tab, it is a dry run, numbered as
a fix, whose files stay with the run.

### Stables are promoted by hand

`.github/workflows/promote.yml`, started from the Actions tab with a beta's tag, tags the same
commit as the stable, `engine-v0.3.0`, and publishes **the beta's own files** under the stable's
name, with the notes since the previous stable, as **Latest**. Then it deletes that number's betas,
releases and tags, and any left of a number already stable: a beta that was still building when its
number was promoted is published after it. The renamed files keep the beta's bytes, so the beta's attestation covers them,
and the SDK inside still says `0.3.0-beta.4` in `dream version`: it names the build that was
checked. Before promoting, the beta passes the checks run before a release until now: every PC
graphics backend, both phones, and Toppler Valley built with it; the workflow's description lists
them. Since [ADR 0153](0153-full-checks-before-a-stable.md), Promote also refuses a beta whose commit
hasn't passed CI's full checks.

GitHub doesn't let a workflow's own token tag a commit whose files in `.github/workflows` differ
from the default branch's, by a release, a push or its API. That happens when a workflow changes
after the beta, and it stopped `0.4.2-beta.11`. Promote then publishes nothing and prints the
`git push` that makes the tag, which the owner runs; run again, it finds the tag on the beta's
commit and does the rest. Rejected: a personal access token or a GitHub App with the `workflows`
permission, a secret to keep and renew that could change any workflow, for a case one command solves.

### Tags

A tag ruleset keeps stable `engine-v*` tags from being moved or deleted, except by the repository's
admin; beta tags, `engine-v*-beta.*`, are free, so Promote can delete them. Creating tags is left to
anyone who can write to the repository, which is the owner and these workflows: a personal
repository's ruleset can't make an exception for GitHub Actions, and a deploy key or GitHub App
would add a secret to keep for no gain while only the owner writes.

### Release branches

A merge into `release/0.3` is numbered the same way within its line, so `0.3.N-beta.M`, promoted the
same way. Such a branch is made only when a stable line needs a fix after `main` has moved on.

## Consequences

- Each merge that gives games something takes a Windows release build, 45 to 75 minutes on
  GitHub's machines, before its beta appears. Merges that only change docs, CI or tests release
  nothing.
- The SDK of a release can be downloaded instead of built: Toppler Valley's runner and anyone else
  unzip it.
- Versions while 0.x: a breaking change raises the line in `CMakeLists.txt` itself, which the
  **Release label** check requires. From 1.0 a feature raises the minor version, which
  `release_version.py` refuses for now, so reaching 1.0 means teaching it that first.
- The existing `0.2.0` release, tagged `0.2.0` by hand with no files, stays as history.
- macOS and Linux SDKs join the releases when their CI does.
