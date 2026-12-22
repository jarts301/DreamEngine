# Fuzzing: looking for inputs that crash the engine

A fuzzer runs a piece of the engine thousands of times a second on inputs it makes up from good
ones, and keeps those that reach new code. Sanitizers stop it at the first wrong use of memory. The
engine's are in `fuzz/`, one for each kind of file and message
([ADR 0142](../adr/0142-sanitizers-and-fuzzing.md)).

## Running them

Build the sanitizer preset, `windows-sanitize` in a Visual Studio prompt or `linux-sanitize` on Linux
with Clang, then run them all for a minute each, as many at a time as the computer has cores:

```bash
cmake --preset windows-sanitize
cmake --build --preset windows-sanitize
python tools/run_fuzzers.py --build build/windows-sanitize --seconds 60
```

`--only model image` runs just those. What they learn stays in the build folder, so the next run goes
on from there.

The same presets run the engine's tests under the sanitizers: `ctest --preset windows-sanitize`.
`windows-full-sanitize` has no fuzzers, and checks the graphics, windows, sound and samples too: build
it in the same way, then `ctest --preset windows-full-sanitize`. Its build folder takes about 30 GB.

## When one finds something

Its input is in `build/<preset>/fuzz/found/<fuzzer>/`. A `crash-` file crashes the engine, a `timeout-`
one takes over 25 seconds, and an `oom-` one takes over 2 GB. To see it again, with the place in the
code:

```bash
build/windows-sanitize/fuzz/dream_fuzz_model build/windows-sanitize/fuzz/found/model/crash-1234
```

`-minimize_crash=1 -runs=100000` before the file makes a smaller one that does the same.

1. **Don't open a public issue or pull request that says how to crash a game** until a release has the
   fix: games that are out have the same mistake.
2. Correct the reader, or report it to the library it is in and patch its overlay port.
3. Add a test with the input to that part's own tests, which run on every platform.

CI runs every fuzzer on each pull request over the same inputs, and `fuzzing.yml` for half an hour each
twice a week. Their logs say only which fuzzer found something. Run that one on your computer, for as
long, to see what.

## Adding one

Write `fuzz/<name>_fuzzer.cpp`, which gives the bytes it gets to the reader, and list it in
`fuzz/CMakeLists.txt` with some good files to start from:

```cpp
#include "fuzz.h"

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static_cast<void>(read_my_format(std::as_bytes(std::span(data, size))));
    return 0;
}
```

- The same bytes must always do the same: no clock, no randomness, nothing kept between calls.
- For messages, `fuzz.h` has a transport whose peers do what the bytes say.
- Where a checksum or a length would refuse nearly every input, put it right first, as
  `save_fuzzer.cpp` and `model_fuzzer.cpp` do.
