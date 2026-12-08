# 0084. macOS on MoltenVK

- Status: Accepted
- Date: 2026-12-08

## Context

Phase 14 of the [roadmap](../roadmap.md) brings the engine to macOS and iOS. Its first step gets
games running on a Mac with what already exists: SDL3 runs there, `miniaudio` speaks CoreAudio,
Linux code paths cover most of what POSIX systems share, and the `vulkan` module can run on Metal
through MoltenVK (Apache 2.0), which the Vulkan SDK installs. The native `metal` backend comes
later, once builds and devices are in hand to check it on.

Building and running on an Apple silicon Mac (M1 Pro, macOS 27, Xcode 27, Vulkan SDK 1.4.363)
found what stood in the way:

- **No Mac surface.** The Vulkan device made surfaces only from Windows and Android windows, and
  the platform interface had no Apple window to give it.
- **MoltenVK is a portability implementation.** The Vulkan loader lists its GPU only to programs
  that ask for portability devices, and a program must turn on `VK_KHR_portability_subset`
  wherever a GPU has it.
- **Comparison samplers.** MoltenVK takes a comparison sampler only as an immutable sampler in a
  descriptor set layout; written into a set, as the shadow slot's was, the validation layer reports
  a portability error on every frame, though the pictures came out right.
- **Apple's C++ library is late with `<charconv>`.** Floating-point `std::to_chars`, which
  `std::format` uses for floats, needs macOS 13.3, and floating-point `std::from_chars` needs
  macOS 26. The `markup` library and two samples read floats with it.
- **Every configuration names its platforms.** A game's `dream.toml`, and every test's, has a
  `[modules.<platform>]` table per platform, and the build stops without one for `macos`.
- **Retina displays.** A window asked for 960×540 draws 1920×1080 pixels on a Retina display, so
  every screenshot check failed against its 960×540 reference before comparing a pixel.
- **POSIX services written for Linux only.** The crash handler, process memory, CPU time and heap
  counting, which the profiler and memory budgets use, had Windows and Linux versions only.

## Decision

- **`macos-debug` and `macos-release` presets**, for Apple silicon (`arm64-osx`), with Ninja as
  every other preset, and a minimum of macOS 13.3. The game template has them too, so games made
  with `dream new` build on a Mac. Universal binaries and the Xcode generator, which iOS signing
  may want, come with the Mac packages and iOS steps.
- **vcpkg builds dependencies for macOS 13.3 too**, through an overlay triplet,
  `cmake/triplets/arm64-osx.cmake`, which the presets add as the Windows one is
  ([ADR 0011](0011-physics.md)). vcpkg's own `arm64-osx` ignores `CMAKE_OSX_DEPLOYMENT_TARGET` and
  builds for the macOS of the machine building: here macOS 27.2, which the linker warned about for
  every library, and which a Mac older than the build machine might not start.
- **`platform::MetalLayer`**, a new kind of native window: the `CAMetalLayer` a window draws into.
  The `sdl3` platform makes a Metal view with each window on macOS and iOS, when the video driver
  is Apple's own (`cocoa` or `uikit`); the `dummy` driver, which tests use, has none. The `metal`
  backend will draw into the same layer.
- **The `vulkan` device turns on portability where the loader or GPU offers it**:
  `VK_KHR_portability_enumeration` with its instance flag, `VK_EXT_metal_surface` on Apple
  platforms, and `VK_KHR_portability_subset` on any GPU that has it. On other GPUs none of these
  exist, and nothing changes.
- **The shadow slot's comparison sampler is immutable**, part of the descriptor set layout, on every
  GPU. It is the sampler every write gave the slot already, so the pictures are the same everywhere.
- **`core::parse_number`** reads floats and doubles, through fast_float (MIT, Apache 2.0 or Boost,
  header-only), with `std::from_chars`'s rules on every platform. The `markup` library, which uses
  nothing from the engine (ADR 0022), calls fast_float itself. Integers still go through
  `std::from_chars`, which Apple's library has had for long.
- **Every configuration in the repository has a `[modules.macos]` table**, the same as its Linux
  one: `vulkan` and `null` for graphics, with no OpenGL, which Apple has deprecated.
- **A window whose frame is compared with a reference draws one pixel per window unit**:
  `platform::WindowSettings::high_pixel_density`, true by default, is false when `[screenshot]`
  names a reference. Games keep the full resolution of Retina displays; checks draw at their
  reference's size, which the system scales up on screen.
- **The POSIX crash handler covers Apple platforms**, renamed from `crash_handler_linux.cpp` to
  `crash_handler_posix.cpp`. On macOS and iOS it names threads with `pthread_threadid_np`, walks the
  stack with `backtrace`, reads memory from `task_info`, reads the stack pointer from the Mach
  context, and counts a fault next to it as a stack overflow for `SIGBUS` as well as `SIGSEGV`,
  as macOS reports both. Its reports name `atos` rather than `addr2line`.
- **Process statistics and heap counting cover Apple platforms**: the physical footprint, which
  Activity Monitor and iOS's memory limits use, as private memory; the resident set and its peak;
  free, inactive and purgeable pages as what is available; `CLOCK_PROCESS_CPUTIME_ID`; and
  `malloc_size` for blocks' sizes.
- **Tests keep the allocations they measure.** Clang may leave out an allocation nothing reads, as
  release builds showed: the memory reserve test calls `operator new` itself, and the process
  memory test fills its block with ones and lets its pointer escape.

## Measurements

On the M1 Pro, with MoltenVK 1.4.2:

- **All 77 CTests pass**, in debug and release builds, five of them new: the crash probe's null pointer, stack overflow, abort,
  assert and terminate reports, which run where crash reports are caught.
- **Every sample's Vulkan check matches its reference**, made on Windows, in debug and release
  builds, with no validation errors
  or warnings: animation, arcade demo, characters, compute, cube, environment, forest, GPU
  particles, input, lights, materials, particles, physics, platformer, render demo, render targets,
  shadows, top-down, Toppler and the interface sample, and the editor's and physics demo's checks
  run clean. The furthest from its reference is the forest, with 0.302% of pixels off by more than
  24, against a limit of 1%; the platformer has 0.195%, and every other sample 0.017% or less, in
  the debug build:

| Sample | Pixels off by more than 24 | Largest difference |
|---|---|---|
| forest | 0.302% | 200 |
| platformer | 0.195% | 214 |
| materials | 0.017% | 161 |
| environment, physics, render demo | 0.011% | 107 to 222 |
| arcade demo | 0.006% | 64 |
| shadows | 0.004% | 142 |
| animation, characters | 0.001% | 115 to 119 |
| every other sample | 0.000% | 0 to 100 |

## Consequences

- Games run on Apple silicon Macs, with every feature the Vulkan backend has, from the same
  `dream.toml` as on other platforms with a `[modules.macos]` table added.
- The shadow slot's sampler can no longer change per write on any GPU. Nothing changed it before.
- One more dependency, fast_float, header-only and in vcpkg.
- Running a game needs the Vulkan SDK installed on the Mac, for the loader and MoltenVK. A game
  carries its own copy once the Mac packages step bundles MoltenVK in the `.app`.
- The device takes the first suitable GPU among equals, so a Mac with another Vulkan driver beside
  MoltenVK, such as the Vulkan SDK's KosmicKrisp, uses whichever the loader lists first. Here that
  was MoltenVK. The `metal` backend, listed before `vulkan`, makes the question moot for games.
- Not checked here: Intel Macs, iOS, and the Windows and Android builds of these changes, which
  touch shared code: the Vulkan device's portability extensions, which those GPUs don't have, the
  immutable sampler, the window's pixel density setting, and the renamed crash handler.
- Jolt's debug builds stop with "No jobs available!" when its job pool's finished jobs return late,
  which happened once in five parallel runs of the whole suite, and in 5 of 80 runs of eight Jolt
  test programs at once. Release builds wait for a job instead. It is not particular to macOS.
