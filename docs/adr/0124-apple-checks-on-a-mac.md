# 0124. Apple checks run on a developer's Mac, not in CI

- Status: Accepted
- Date: 2026-12-17

## Context

Test CI (the [release plan](../release-plan.md)'s step 1) builds and tests every pull request on
Windows, for Android and in Linux containers. Nothing builds the engine on a Mac: Apple-only code
breaks unseen until someone builds on one. `system_http`'s NSURLSession sender, merged with online
play's step 4, shadowed its function's parameters in a block, which warnings as errors stop; no Mac
or iPhone build of `main` compiled after it, and nothing noticed. The samples' Metal checks
(ADR 0090) and the iPhone checks (ADR 0092) only run by hand.

Issue [#124](https://github.com/jarts301/DreamEngine/issues/124) planned Apple builds in CI. Two
ways were tried or weighed.

**GitHub's macOS runners**, free for a public repository. A macOS job and an iOS Simulator job
were written and run on `macos-26`, the arm64 image with Xcode 26:

- **Runners weren't there.** Five times in one day, jobs waited for an arm64 Mac and were cancelled
  with "The job was not acquired by Runner of type hosted even after multiple attempts", GitHub
  noting that "Due to capacity constraints, jobs targeting macOS arm64 runners may experience
  longer queue times". "CI passed" would fail on pull requests that broke nothing.
- **Their GPU isn't a Mac's.** The runners are virtual Macs with a paravirtual Metal device. In
  their Simulator, every sample's MoltenVK check aborted once its device was made, a Metal check
  crashed, and later checks slowed until they timed out. On an M1 Pro, every sample passes in the
  Simulator on iOS 18.1 and 26.0, and on the Mac itself, on Metal and on MoltenVK. A check that
  fails only on the runner tells nothing about games.
- **Each run starts from nothing**: autotools, the Vulkan SDK through LunarG's installer, and every
  vcpkg library on 3 cores, until the cache fills.

**A self-hosted runner on the maintainer's Mac**, started by hand, with a real GPU and everything
installed. The repository is public: a runner runs whatever code the workflow is started on, as
the user who runs it, with that user's files, keychain and network. Only people who can write to
the repository can start a `workflow_dispatch` workflow, but one started on someone else's branch,
or a workflow file changed by a pull request, runs their code on the machine. The risk to a
personal machine outweighs what CI would add over the same checks run by hand on it.

## Decision

- **No Apple jobs in GitHub Actions.** CI stays as it was: Windows, Android, the server containers
  and the layer rules. Issue #124 closes with this decision.
- **Apple checks run by hand, on a Mac with Apple silicon**, before merging a pull request that
  changes Apple code (`.mm` files, `#if __APPLE__`, the `metal` module, Apple packaging), the
  renderer or the graphics modules, or what every platform builds, such as a library's headers.
  The pull request's "Checked" section says which ran:
  1. `cmake --workflow --preset macos-debug`: the build and every test.
  2. `MTL_DEBUG_LAYER=1 python3 tools/mac_checks.py` and
     `python3 tools/mac_checks.py --backend vulkan`: every sample's picture against its reference,
     on Metal under its validation and on MoltenVK.
  3. The `ios-simulator-debug` build with `DREAM_IOS_TEST_APPLICATION_ID` set, its check packages,
     and `python3 tools/iphone_checks.py --simulator booted`: each sample's Metal picture against
     its MoltenVK one in the Simulator.
  4. For a change iPhones see differently, such as touch, safe areas or the app's lifecycle, the
     same checks on an iPhone over USB (ADR 0092); for a network change, `arcade_duo`'s online
     checks there too (ADR 0126).
- **`tools/mac_checks.py`** runs each `dream_<sample>_<backend>_check` program from its own folder,
  where it draws its fixed view in a hidden window and compares frame 60 with its reference. A
  check fails if it fails, crashes, times out, logs an error, or takes a picture it doesn't match;
  one with no picture, such as the physics demo's scripted run, is judged by its run alone. It
  writes each check's log and picture, and a summary.
- **`tools/iphone_checks.py --simulator <udid>`** runs the iPhone checks in a booted Simulator
  through `simctl`, in place of `devicectl`; its build needs no provisioning profile. For a check
  that crashed, on a phone or in the Simulator, the crash report is copied out of the app's data
  beside its log, before the next check's install replaces it.

## Consequences

- An Apple-only break reaches `main` if no one runs the checks; the Windows and Android jobs still
  build most of the engine's code. The `system_http` error is fixed here, and with it Mac and
  iPhone builds of `main` compile again.
- Building against the Vulkan SDK 1.4.370, which the runner used, also showed that its headers
  dropped `const` from `VkMetalSurfaceCreateInfoEXT::pLayer`; the Metal surface now takes the
  field's own type, so the `vulkan` module builds with 1.4.363's headers and with 1.4.370's.
- Releases with Mac and iPhone builds, for the engine's SDK (the release plan's last step) or for
  games (the template's release workflow), are made on a Mac by hand, with `<game>_release`, until
  a Mac in CI is worth its cost: a paid hosted runner, or a machine kept only for builds.
- The decision can be reopened if GitHub's arm64 Macs become dependable and their Simulator runs
  the checks as a Mac does; the jobs tried here are in this decision's pull request's history.
