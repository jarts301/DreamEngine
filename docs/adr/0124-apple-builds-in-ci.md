# 0124. Apple builds in CI

- Status: Accepted
- Date: 2026-12-17

## Context

Test CI (the [release plan](../release-plan.md)'s step 1) builds and tests every pull request on
Windows, for Android and in Linux containers. Nothing built the engine on a Mac: Apple-only code,
such as `system_http`'s NSURLSession sender, broke unseen until someone built on one. The samples'
Metal checks (ADR 0090) and the iPhone checks (ADR 0092) only ran by hand.

GitHub's macOS runners cost a public repository nothing. Their arm64 machines are virtual Macs
with Apple silicon, a paravirtual Metal GPU and the iOS Simulator, but no Vulkan SDK.

## Decision

- **Two jobs in `.github/workflows/ci.yml`, on `macos-26`**, the runner image with Xcode 26 and its
  Metal Toolchain, both part of "CI passed":
  - **macOS (macos-debug)**: `cmake --workflow --preset macos-debug`, which configures, builds and
    runs every test; then every sample's Metal check, under Metal's validation
    (`MTL_DEBUG_LAYER=1`), and its MoltenVK check, with `tools/mac_checks.py`.
  - **iOS Simulator (ios-simulator-debug)**: the `ios-simulator-debug` build, every check's
    package, and the checks run in a booted Simulator with `tools/iphone_checks.py --simulator`.
- **`tools/mac_checks.py`** runs each `dream_<sample>_<backend>_check` program from its own folder.
  Each draws its fixed view in a hidden window and compares frame 60 with its reference picture,
  as on a developer's Mac. A check fails if it fails, crashes, times out, logs an error, or takes a
  picture it doesn't match; a check with no picture, such as the physics demo's scripted run, is
  judged by its run alone.
- **`tools/iphone_checks.py --simulator <udid>`** runs the same checks as on an iPhone, through
  `simctl` in place of `devicectl`. The Simulator's screen isn't a reference's size either, so, as
  on a phone, each sample's Metal picture is compared with its MoltenVK one.
- **`.github/actions/apple-setup`** installs what the image lacks: autotools, for libsodium; the
  Vulkan SDK, with LunarG's installer run unattended, its system-wide part in `/usr/local`,
  MoltenVK, an optional part since 1.4.370, and its iOS part; and vcpkg at the manifest's baseline,
  with its built libraries cached between runs, as on Windows.
- **Each job uploads its checks' pictures and logs** as an artifact, `mac-checks` or
  `simulator-checks`, kept whether the checks pass or fail.

## Consequences

- Every pull request that changes code builds and tests on a Mac, and builds for the Simulator.
- An Apple-only error got through to `main` before this: `system_http_apple.mm` shadowed its
  function's parameters in a block, an error with warnings as errors. It's fixed here.
- The jobs wait for GitHub's macOS arm64 runners, which can be short: a job that waits too long
  is cancelled with "The job was not acquired by Runner of type hosted", and "CI passed" fails
  until it is run again.
- Checks on an iPhone stay by hand, over USB (ADR 0092), as do Mac and iPhone releases, which the
  game template's release workflow can't build without a Mac runner of its own.
- The Vulkan SDK's version is pinned in the workflow, `VULKAN_SDK_VERSION`, and raised by hand.
