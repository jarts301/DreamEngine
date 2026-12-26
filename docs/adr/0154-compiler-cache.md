# 0154. Pull requests reuse what main compiled

- Status: Accepted
- Date: 2026-12-25

## Context

Without the samples' GPU checks ([ADR 0153](0153-full-checks-before-a-stable.md)), the Windows job
took 26 minutes in the first pull request without them, still the longest by 10 minutes. Each run
compiled the whole engine again, while a typical change recompiles about 1% of it: over the merges
measured, 5% on average, and 65% for the worst, which changed a header that most files include.

## Decision

The Windows job of `ci.yml` compiles through [ccache](https://ccache.dev), which returns the object
file of an earlier compile when the compiler, its options, the source and every file it includes are
the same.

- **Only `main` writes it.** Its runs save the cache, without what they no longer compiled. A pull
  request reads the newest one and saves nothing, so none can change what another one uses.
- **The full checks reuse nothing**: every night and when run by hand, they compile everything again,
  and on `main` replace the cache with what they made. So a beta becomes stable only after a build
  from its sources alone.
- **Releases don't use it at all**, since a release states which workflow and commit made it
  ([ADR 0110](0110-sdk-releases-from-every-merge.md)), and neither do games' workflows.
- ccache's version and SHA-256 are in the workflow, like Ninja's. It is a program from outside that
  CI now runs, and one more to update by hand.

A `.pdb` shared by many object files can't be kept that way, so CI puts the debug information in each
object file, with `CMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded`, as release builds already do
([ADR 0048](0048-release-pipeline.md)). `cmake/DreamTargets.cmake` follows that variable, and builds
on a PC stay as they were.

Measured on a PC, from an empty build folder, as minutes of work added over all cores:

| Build | Compile | Link | Shaders, textures and the rest | All |
|---|---|---|---|---|
| Without the cache | 19.8 | 6.6 | 18.2 | 44.6 |
| Filling it | 22.8 | 13.2 | 19.3 | 55.3 |
| With everything in it | 1.3 | 8.3 | 19.5 | 29.1 |

The cache took 300 MB of the 10 GB that GitHub keeps for the repository.

Rejected: sccache, which does the same with a server in the background, a larger program with nothing
here that needs it. Also rejected: caching the whole build folder, 35 GB, whose files Ninja judges by
dates that a checkout changes.

## Consequences

- The more files a change makes the compiler read again, the less it saves; one to a header that
  everything includes saves almost nothing.
- A run that fills the cache takes longer than one without it: the nightly one, and any after the
  runner's compiler changes.
- A merge with `release: none` builds nothing on `main`, so the cache gets its changes at the next
  build there, that night's at the latest.
- Were ccache to return a wrong file, a pull request could pass or fail wrongly. The full checks,
  which reuse nothing, would show it before a stable.
