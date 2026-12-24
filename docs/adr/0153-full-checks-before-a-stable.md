# 0153. Shorter checks for each change, full checks before a stable release

- Status: Accepted
- Date: 2026-12-24

## Context

A pull request waited about 36 minutes for CI, and up to 46, almost all of it for one job: the
Windows build and its tests. Measured over twelve runs, that build took 24 to 37 minutes. Of the 364
programs it made, 140 were the samples' GPU checks ([ADR 0021](0021-screenshot-tests.md),
[0051](0051-feature-samples.md)), one for each graphics backend. CTest doesn't run them, since
GitHub's runners have no GPU: they were built and thrown away, with their own copies of the samples'
textures and models. In a build timed step by step on a PC, they were 38% of the work.

What building them does prove is that they still build, for the owner to run before a release.

## Decision

### Two sets of checks

| | When | What |
|---|---|---|
| Shorter | Every pull request and merge, and the release build | Everything as before, every test included, without building the samples' GPU checks |
| Full | Every night on `main`, or by hand from the Actions tab | The same, and the GPU checks built too |

`DREAM_BUILD_GPU_CHECKS`, on unless a build turns it off, decides. Off, `samples/cmake/GpuChecks.cmake`
takes the programs named `dream_<sample>_<backend>_check` out of a build of everything, except any
that CTest runs. They are still configured, so a mistake in their lists of modules is found at once,
and each can be built by its name. On a PC nothing changes.

Both sets are `ci.yml`'s, so they can't drift apart. A night when `main` is still at a commit that
passed the full checks skips the builds.

### A stable needs the full checks

`promote.yml` refuses a beta whose own commit hasn't passed the full checks, before it tags or
publishes anything, and prints the command that runs them on the beta:

```bash
gh workflow run ci.yml --repo jarts301/DreamEngine --ref engine-v0.5.4-beta.2
```

`tools/full_checks.py` decides, for Promote and for the nightly run: only a run by night or by hand,
of that commit, that ended well counts, and when GitHub can't be asked it fails rather than guess.
The checks on real GPUs, on both phones and with Toppler Valley stay the owner's, as in
[ADR 0110](0110-sdk-releases-from-every-merge.md).

Rejected: a `dev` branch whose pull requests run the shorter checks, merged into `main` with the full
ones. Betas and stables already make that split, and it would add a second branch to protect, a merge
of everything twice, and a longer way for a change to reach games. Also rejected: one sample that
joins all of them, only for CI. It would save more, but no longer show that each sample builds,
starts and draws its picture by itself, and one that crashes would hide the rest.

## Consequences

- A GPU check that no longer compiles is found the night after its merge, not in its pull request.
- A beta promoted the day it was made needs its full checks started by hand, and their wait. So does
  one that isn't `main`'s newest commit at night, or that comes from a release branch.
- Every sample is still built, and every test still run, for each pull request.
