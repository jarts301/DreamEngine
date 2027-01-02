# Plan: SDK releases from every merge

**State:** Accepted, 2026-12-13, with the recommended answer to each of the decisions at the end.
The steps below are done in order, one pull request each; ADR 0110, in step 4, records the result.
Steps 1 to 5 are done: CI runs on every pull request; since 2026-12-14 the rulesets of section 3
are on, so nothing reaches `main` without a pull request, a release label and green checks;
`tools/release_version.py` numbers a release, which CMake stamps into the engine and the SDK; and
`release.yml` and `promote.yml` publish betas and stables, as
[ADR 0110](adr/0110-sdk-releases-from-every-merge.md) records. On 2026-12-14, step 5 published the
first betas and promoted `0.3.0-beta.3` to [`0.3.0`](https://github.com/jarts301/DreamEngine/releases/tag/engine-v0.3.0),
the first stable with an SDK; Toppler Valley's release workflow downloads it (TopplerValley#6).
Only step 6 is left, with Phases 14 and 15.

**Goal:** every pull request merged into `main` makes a new SDK version by itself, numbered by
the kind of change it is, and published on the repository's
[Releases page](https://github.com/jarts301/DreamEngine/releases) as a beta. A stable release is one
click on a beta that passed its checks. Fixes to a stable line that `main` has moved past go on a
release branch.

## 1. What exists today

| Part | Today | Gap |
|---|---|---|
| Version | `0.3.0` (`0.2.0` until step 5) in `CMakeLists.txt`, repeated in `vcpkg.json`, raised by hand. While 0.x, a change that can break games raises the minor version, and `find_package` only accepts the same minor (ADR [0045](adr/0045-installable-sdk.md)) | Nothing says what kind of change a pull request is, so nothing can number it |
| Release workflow | [release.yml](../.github/workflows/release.yml): a tag `engine-v<version>` builds and tests the Windows release, installs the SDK, and makes a **draft** release with `DreamEngine-<version>-sdk-windows.zip` and the tools' symbols. Run by hand, it is a dry run (ADR [0048](adr/0048-release-pipeline.md)) | Started by a tag pushed by hand. It takes 45 to 75 minutes on GitHub's Windows machines |
| Releases page | One release, `0.2.0`, made by hand on 2026-12-10 with a tag `0.2.0` and **no files** | Its tag doesn't match the workflow's `engine-v` names, so the workflow never built it |
| Test CI | [ci.yml](../.github/workflows/ci.yml) builds and tests Windows and Android, but only when started by hand. Since step 1, it runs on every pull request and every push to `main`, but skips the builds when only documentation changed or the merged pull request is `release: none` | Merges weren't tested on GitHub at all |
| Branches | Short-lived branches, one per pull request, merged with squash, so each pull request is one commit whose subject is its title. `offline-web` is a separate line that must never be merged (its own check guards that) | `main` had a ruleset that refused deletion and force pushes, wanted pull requests and required the offline-web check, but allowed any merge method, and required no build or test. Since step 2 it is section 3's |
| SDK refresh | By hand: an SDK built on this PC and installed into `DevTools`, which Toppler Valley and its runner use | Games can't name the SDK version they were built with, or download it |

## 2. Versions

### Numbers

[Semantic Versioning](https://semver.org): `MAJOR.MINOR.PATCH`, with pre-releases as
`MAJOR.MINOR.PATCH-beta.N`. The 0.x rule stays, since `find_package` relies on it:

| Kind of change | While 0.x | From 1.0 |
|---|---|---|
| Can break games: an interface, a CMake function, `dream.toml` or an asset format changes | Minor: 0.3.4 → 0.4.0 | Major: 1.3.4 → 2.0.0 |
| A feature, which breaks nothing | Patch: 0.3.4 → 0.3.5 | Minor: 1.3.4 → 1.4.0 |
| A fix | Patch | Patch |
| Nothing a game gets: docs, CI, tests, samples, the roadmap | No release | No release |

1.0 comes after step 9 of the roadmap's
[Phase 18](roadmap.md#phase-18-third-person-games-in-rich-places), the PC and Mac releases of
third-person games, as decided on 2026-12-28: that phase still grows and changes interfaces. Until
then versions stay 0.x, and `tools/release_version.py`, which takes only those, learns 1.x first.

### The kind comes from a label

Each pull request carries exactly one of four labels: `release: breaking`, `release: feature`,
`release: fix` or `release: none`. A required check, **Release label**, fails until it has one,
and fails a `release: breaking` pull request that doesn't raise the version in `CMakeLists.txt`,
or whose description's **Upgrading** section is empty. That section says what a game must change
to build and run on the new version, step by step; the release notes' line links to the pull
request, so games find it from there.
Sessions that open pull requests add the label in `gh pr create --label`; the label can be changed
until the merge.

Why labels, and not [Conventional Commits](https://www.conventionalcommits.org) prefixes such as
`feat:` in titles: titles here are plain sentences, and they become the release notes as they are;
a label can be fixed after the pull request is opened, where a title prefix is easy to get wrong;
and GitHub's own release notes already sort by label (step 2 below).

### Where the number lives

`CMakeLists.txt` and `vcpkg.json` keep holding a version, but it means **the next stable line**:
`0.3.0` there means "the next stable release is in 0.3". A breaking pull request raises it itself,
as it does today, which is also what the **Release label** check looks for. The patch number and the
`-beta.N` are worked out from the tags when releasing, and stamped into the build: the SDK's
`DreamEngineConfigVersion.cmake`, `dream version`, and the version the engine logs.

So no workflow ever commits to `main`: there is no "Raise the version" commit after each merge,
nothing has to get around branch protection, and two merges close together can't race to change
the same line.

Rejected: a bot that commits the new number to `main` after each merge (it needs a token that can
push past protection, and doubles the history); and a "release pull request" that collects changes
until merged, as [release-please](https://github.com/googleapis/release-please) does (it fits
Conventional Commits, and it delays every release until someone merges it, which is not what this
plan wants).

### How each merge is numbered

When a pull request is merged into `main`, the release workflow:

1. Reads the label. `release: none` stops here.
2. Takes the line from `CMakeLists.txt`, say `0.3.0`, and the newest **stable** tag in that line.
   With none, the next stable is `0.3.0`; after `engine-v0.3.2`, it is `0.3.3`.
3. Counts the betas of that number already tagged: the new one is `engine-v0.3.3-beta.4`.
4. Builds and tests at that version, and only if that passes, tags the merge commit and publishes
   the release as a **pre-release** with its files.

A beta holds everything merged before it, so if several merges arrive while one builds, GitHub keeps
only the newest waiting run; numbers stay in order, and a skipped merge is in the next beta.

### Stable releases

A **Promote** workflow, started on the Actions tab with a beta's tag, makes it stable:

- it tags the same commit `engine-v0.3.3`;
- publishes a release with **the beta's own files**, renamed, so what was checked is what ships;
- writes the notes since the previous stable, and marks it **Latest**.

If a workflow file changed after the beta, GitHub doesn't let Promote make the tag. It then stops
before publishing and prints the command to run on the owner's PC; run it, then Promote again.

Before promoting, the beta passes the checks the user runs today: every PC graphics backend, both
phones, and Toppler Valley built with it. A checklist in the Promote workflow's description lists
them. Promote itself refuses a beta whose commit hasn't passed CI's full checks, which run every night
([ADR 0153](adr/0153-full-checks-before-a-stable.md)). A fix-only beta could be promoted automatically later, once the checks run in CI.

Release candidates (`-rc.N`) aren't needed: a beta that was checked plays that part.

## 3. Branches

**Trunk-based**, as now, with rules written down and enforced:

- `main` is always releasable. Every change reaches it through a pull request, merged with
  **squash** only, so its title is the commit and the release notes' line.
- Work branches are short-lived, one per pull request, deleted after the merge. Names stay free;
  a prefix such as `fix/`, `feature/` or `docs/` is suggested, not checked.
- **Release branches** `release/0.3` are made only when needed: when a stable line needs a fix
  after `main` has moved to the next line, such as 0.4. The fix lands on `main` first and is then
  cherry-picked into `release/0.3` by a pull request. Merges there make `0.3.N-beta.M` the same way,
  promoted the same way. A line without a release branch gets no more fixes; that is the default.
- `offline-web` stays as it is: its own line, never merged into `main`.

Rejected: GitFlow, whose `develop` branch doubles every merge for a single maintainer and delays
releases; and a release branch for every release, which is work for nothing until a fix needs it.

### Protection on GitHub

A ruleset for `main`, and the same one for `release/*`:

| Rule | Why |
|---|---|
| Pull requests required, with no approvals required | The user merges their own pull requests; GitHub doesn't let authors approve them |
| Squash only | One commit, one line in the notes |
| Required checks: **offline-web stays out of main**, **Release label**, and **CI passed**, which waits for CI's build and test jobs | Nothing untested or unlabeled is released |
| No force pushes and no deletion | Tags point at commits that must stay |

A second ruleset, **Outside pull requests need the owner's approval**, on the same branches: a pull
request needs one approving review, given after its last push, which only the owner can give, since
only they can write to the repository. The repository's admin may bypass it, on pull requests
only, so the user merges their own by ticking GitHub's bypass box; being a separate ruleset, that
bypass skips only the approval, never the first ruleset's checks.

And a tag ruleset: stable `engine-v*` tags can't be moved or deleted, except by the repository's
admin; beta tags, `engine-v*-beta.*`, are free, so Promote can delete them. Making tags is left to
whoever can write to the repository, the owner and the workflows: GitHub doesn't let a personal
repository's ruleset make an exception for GitHub Actions, and a deploy key or GitHub App would be
a secret to keep for no gain.

## 4. CI

- **Test CI comes back on for pull requests** (step 1 below). Without it, betas would be the first
  build of each change on GitHub. The repository is public, so GitHub's standard machines cost
  nothing. Pull requests run the layer check, the Windows debug build and tests, the Android build,
  and the tests under sanitizers on Linux; the release build, the slower one, runs only when releasing.
- CI stays fast enough to wait for: games that use the same shaders in the same formats share one
  compiled set instead of compiling it each (about 17,000 identical compiles on Windows before),
  Windows runs its tests 4 at a time, and a pull request that only changes Markdown files skips the
  builds. One job, **CI passed**, sums up the others for the rulesets. The samples' GPU checks, which
  no runner can run, are built every night instead of for each change
  ([ADR 0153](adr/0153-full-checks-before-a-stable.md)), and the Windows build reuses what `main`
  last compiled ([ADR 0154](adr/0154-compiler-cache.md)).
- The workflows and shell scripts are checked too, in a job of about a minute beside the others.
  Actions are named by their commits, downloads are checked by their SHA-256, and a closed pull
  request's caches are removed ([ADR 0140](adr/0140-workflow-safety.md)).
- The libraries' licenses are checked beside them, and a workflow asks every day whether any library
  has a published vulnerability ([ADR 0141](adr/0141-checking-libraries.md)).
- A Linux job runs the tests that need no window with checks of every use of memory, and the fuzzers
  over the same inputs each time. Another workflow runs the fuzzers for longer twice a week,
  and one runs all of the Windows build's tests with those checks every week
  ([ADR 0142](adr/0142-sanitizers-and-fuzzing.md)).
- Tags made with the workflow's own token don't start other workflows, so one workflow builds,
  tests, tags and publishes, in that order; a failed build leaves no tag.
- Each release carries a list of its libraries, to ask at any time whether one has a published
  vulnerability ([ADR 0145](adr/0145-libraries-of-each-release.md)).
- Each release carries `SHA256SUMS`, and a build provenance attestation from
  [actions/attest-build-provenance](https://github.com/actions/attest-build-provenance), which lets
  anyone check that a file was built by this workflow from that commit.
- The release notes come from `.github/release.yml`, GitHub's own notes configuration, sorted by
  label into **Breaking changes**, **Features** and **Fixes**, leaving `release: none` out.
  The Releases page is the changelog; no `CHANGELOG.md` is kept, since a bot would have to commit it.
- Betas pile up, one per merge. When a stable is promoted, the betas of its number are deleted,
  releases and tags, with any left of a number already stable; stables are kept forever.

SDKs for macOS and Linux join the release when their CI does: macOS with Phase 14's Apple builds in
CI, Linux with Phase 15's Linux step. Until then, the release has the Windows SDK only, as now.

## 5. Games

- A game asks for a line, as it does today: `find_package(DreamEngine 0.3 REQUIRED)`.
- Toppler Valley's runner, and anyone else, unzips a release instead of building the SDK: refreshing
  the SDK becomes downloading one.
- Later, `dream sdk install <version>`, which downloads, checks `SHA256SUMS` and unzips a release.
  It is optional and left for after this plan.

## 6. The steps

Each step is one pull request, checked as usual on Windows and the phones where it touches the
build.

| # | Step | Done when |
|---|---|---|
| 1 | **Test CI on pull requests**, done: the layer rules, the Windows debug build and tests, and the Android debug build with the samples' APKs, with vcpkg's built libraries kept between runs; a newer push replaces a run still going. Apple builds and checks stay on a Mac, by hand ([ADR 0124](adr/0124-apple-checks-on-a-mac.md)) | `ci.yml` runs on every pull request and push to `main`, and passes on `main` |
| 2 | **Labels and rules**, done: the four labels, the **Release label** check, `.github/release.yml`, a pull request template that asks for the label; then the rulesets of section 3, which the user turns on in the repository's settings, or I do through GitHub's API with the user's OK | A pull request can't be merged without a label and green checks |
| 3 | **Version tool**, done: `tools/release_version.py`, with tests, works out the next version from the tags, the label and `CMakeLists.txt`; CMake takes the full version, `-beta.N` included, and stamps it into the installed SDK | The tool's tests pass, and an SDK installed at `0.3.0-beta.2` says so in `dream version` and `find_package` |
| 4 | **Release workflows**, done: `release.yml` runs on merges to `main` and `release/*` and publishes betas; `promote.yml` makes stables and prunes betas. ADR 0110 records this plan, replacing the tag part of ADR 0048 | A test merge makes a beta with its files, and promoting it makes a stable |
| 5 | **First releases**, done: `main` raised to `0.3.0`, since much has changed since 0.2.0; the first beta; checks on the phones and with Toppler Valley; promotion to `0.3.0` of `0.3.0-beta.3` or later, back under MIT (ADR 0112); Toppler Valley's runner uses the release | `engine-v0.3.0` is **Latest** on the Releases page with its files |
| 6 | Later: macOS and Linux SDKs in releases, and `dream sdk install` | With Phases 14 and 15 |

## 7. Decisions

Made on 2026-12-13: the recommended answer to each.

| # | Question | Decided | Other choices, rejected |
|---|---|---|---|
| 1 | Is a stable released by hand or by itself? | By hand: a Promote click on a checked beta | Every merge is stable, with no betas; or fixes promoted by themselves |
| 2 | Tag names | Keep `engine-v0.3.0`, as ADR 0048 and the workflow have it | `v0.3.0`, GitHub's usual form; the game template keeps `v` for games either way |
| 3 | The existing `0.2.0` release, which has no files | Keep it as history, and say in its notes that 0.3.0 is the first with an SDK. It was deleted before 0.3.0 came out; its tag `0.2.0` stays, and 0.3.0's notes start from it | Delete it, or build its files from `2a5570a` |
| 4 | The kind of change | Labels | Conventional Commits prefixes in titles |
| 5 | Old betas | Deleted once their stable is out | Kept |
| 6 | Branch protection | Turned on as section 3 says | Left off, with the checks only reporting |
