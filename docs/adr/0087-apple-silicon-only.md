# 0087. Macs with Apple silicon only

- Status: Accepted
- Date: 2026-12-08

## Context

Step 1 of Phase 14 planned universal binaries: programs holding arm64 and x86-64 code, so Mac
games would run on Intel Macs as well as on Apple silicon. Their only purpose is Intel Macs: Apple
silicon runs arm64 natively, and iPhones and iPads are arm64 alone.

They would cost a second build of every vcpkg library for x86-64, joined to the arm64 one with
`lipo`; a `macos-universal` preset; twice the code in every package; and an Intel Mac to check
them on, since MoltenVK behaves differently on Intel's and AMD's GPUs than on Apple's. Apple sold
its last Intel Mac in 2023, and has said macOS 26 is the last release for them. Rosetta, which runs
x86-64 programs on Apple silicon, runs the other way round only.

## Decision

DreamEngine supports Macs with Apple silicon only.

- The `macos` presets build arm64, as they do now; no `macos-universal` preset or x86-64 build is
  made, and Phase 14's roadmap drops universal binaries.
- A Mac package's Vulkan loader and MoltenVK, which the Vulkan SDK ships universal, are thinned to
  arm64 with `lipo` when packaged, since the x86-64 half could never run.
- Rendering on Apple GPUs is what's checked: MoltenVK now, Metal later. Intel's and AMD's GPUs in
  Macs aren't.

## Consequences

- An Intel Mac can't run a game: the system refuses the program, as one for another architecture.
  A store page or download page should say "Apple silicon" in its requirements; the Mac App Store
  lists it from the program alone.
- Packages are smaller: Toppler's `.app` loses about 6 MB of x86-64 code from MoltenVK and the
  loader.
- Steam's Mac players on Intel Macs can't buy a game for the Mac. Supporting them later would mean
  universal binaries and an Intel Mac to check on, as first planned; nothing in the engine stands in
  the way.
