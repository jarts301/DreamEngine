# 0142. Tests under sanitizers on Linux, and fuzzers for files and messages

- Status: Accepted
- Date: 2026-12-22

## Context

The engine reads files that come from outside, such as models, textures, sounds and saves, and
messages that anyone on the internet can send. A mistake there can crash a game or a server, or do
worse. [ADR 0139](0139-secrets-and-untrusted-sizes.md) corrected those found by reading the code, and
left for later a search by machine.

The tests check results. A read past the end of a buffer often gives the right result anyway, on
the machine that runs the tests.

[ADR 0022](0022-licenses-and-frozen-libraries.md) kept Linux out of CI. Its compilers have the best
tools for this, and dedicated servers run on it.

## Decision

### Sanitizers

The `linux-sanitize` preset builds the engine with Clang's AddressSanitizer and
UndefinedBehaviorSanitizer, which stop the program at the first use of memory or arithmetic that C++
doesn't allow, and runs the tests. The libraries are built with AddressSanitizer too, by a vcpkg
triplet of its own. `windows-sanitize` is the same with MSVC's AddressSanitizer, to use on a PC;
there the libraries that vcpkg builds aren't checked inside.

`windows-full-sanitize` checks all that `windows-debug` builds, with graphics, windows, sound, the
samples and the editor, in the same way. In all three, a sanitizer's report fails a test even when the
test passes by a line in its log.

These builds have no game, and modules are built only for a game that lists them
([ADR 0006](0006-module-system.md)). `DREAM_BUILD_ALL_MODULES` builds and tests every module but those
for a system's graphics, windows or sound, listed in `cmake/DreamSanitizers.cmake`. A new module is
in unless it is added there. `tools/sanitize/vcpkg.json` lists the libraries, and a test keeps it to
the engine's versions.

### Fuzzers

`fuzz/` has a fuzzer for each kind of file and each reader of messages, with
[libFuzzer](https://llvm.org/docs/LibFuzzer.html), which comes with Clang and with Visual Studio. It
changes good inputs over and over, keeping those that reach new code. `tools/run_fuzzers.py` runs
them all; the [guide](../guides/fuzzing.md) says how, and how to add one.

### When they run

- **On every pull request**, a CI job runs the tests under the sanitizers, then each fuzzer over the
  same inputs every time, so a pull request fails for what it changes and not by luck. "CI passed"
  needs it.
- **Twice a week**, `fuzzing.yml` runs each fuzzer for half an hour, from what it learned before.
- **Once a week**, `windows-sanitizers.yml` builds `windows-full-sanitize` and runs its tests. It takes
  too long for every pull request, and most of what it checks, the Linux job has checked already.

Their logs are public, so they say which fuzzer found something and not what: games that are out
would have the same mistake. The fuzzers find it again on a PC.

### What they found first

- **Textures.** The KTX decoder believed what a file says in the blocks before its pixels, and
  libktx went on when it couldn't read the tables of an ETC1S texture. The decoder now checks those
  blocks, and a patch in the `ktx` overlay port makes libktx refuse the texture. Since the
  first long runs, a texture that takes more than 512 MB once decoded is refused too, and a second
  patch brings Basis Universal's own correction of how it reads such tables, which KTX-Software
  doesn't have yet.
- **Settings and scenes.** toml++ assumes some things about the text before it checks them. A patch
  in its overlay port takes those assumptions out, so that the checks after them refuse the text.
  Since the first long run, names can't be empty and tables can be 32 deep, with a second patch for
  the names.
- **Tile maps.** Since the first long run, a layer's size is checked against its cells first.
- **Skies.** An `.hdr` image could ask for far more memory than its file could fill. This one was
  found by reading, while writing its fuzzer.
- **Models.** cgltf read numbers where they lie in the file, which C++ allows only at some
  addresses. A patch in its overlay port copies them out first. A later run on `main` found one that
  the patch had missed, where it checks a mesh's indices, and reading the rest found two more.
- **Images.** stb_image copied no bytes to a null address when a PNG's first data chunk is empty. It
  did no harm; a patch in a new overlay port for stb leaves the copy out. Since the first long runs,
  what an image claims is checked against its file before stb_image reads it, and one that takes more
  than 512 MB once decoded is refused. So is a model whose images take far more than their files could
  hold.
- **2D physics.** Chipmunk's release builds let the compiler assume that no number is infinite, while
  Chipmunk gives an infinite mass to what can't move. With Clang, things fell through the ground.
  Its overlay port builds it without that option. The tests on other systems use debug builds of the
  libraries, or MSVC, which never had it.
- **CMake.** The script that writes a game's asset database didn't say which CMake it is for, so it
  failed with any before version 4.
- **Writing.** The archive writer gave `fwrite` no address for an empty asset, and libktx's encoder
  took memory one way and gave it back another. Neither did harm on the systems the engine runs on.

The readers of messages, saves, sounds and translations had nothing to correct, and neither had
what only the Windows build checks: Vulkan, OpenGL and DirectX, windows, sound and the samples.

Rejected: OSS-Fuzz, which takes projects many others depend on; MemorySanitizer, which needs the
standard library rebuilt too; and fuzzing fonts, which come with the game and are read by
stb_truetype, whose author says not to give it untrusted ones.

## Consequences

- Linux is built and tested in CI, without graphics, windows or sound. It still isn't a platform
  games are supported on: that is the roadmap's Phase 15.
- A mistake that a fuzzer finds gets a test with the input that showed it, in the tests that run
  everywhere.
- A mistake with memory in Vulkan, DirectX, SDL, PortAudio or the editor can be in `main` for up to a
  week before it is found, and only where a test goes. Metal isn't checked this way, nor is anything
  that only Android or Apple's systems run.
- A fuzzer that finds nothing doesn't prove there is nothing.
