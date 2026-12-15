# 0116. Texture cooks that hung forever

- Status: Accepted
- Date: 2026-12-15

## Context

Builds sometimes stopped for good near their end: one `ktx create` cooking a texture (ADR 0024)
had used a twentieth of a second of CPU and never finished, and Ninja waited on it. Killing it
failed that step, and building again finished in seconds. It happened on different textures and in
different builds, and more and more often as games added textures: a Windows build now runs about
1,350 cooks, as many at once as the machine has cores.

Running the build's cook (`--encode uastc --zstd 18 --generate-mipmap`, KTX-Software 4.4.2, the
version vcpkg's baseline has) 48 to 128 at a time, as Ninja does, hung 3 of 423,821 cooks. The
debugger's stacks of all three were the same:

- the main thread in `basisu::job_pool::~job_pool`, joining a worker thread;
- that worker in `job_pool::job_thread`, asleep in `condition_variable::wait`.

Basis Universal's `job_pool`, which libktx makes for each image it encodes, with a thread for each
core, stops its workers by setting `m_kill_flag` and waking them, but sets the flag without holding
the mutex they wait on. A worker checks the flag while holding the mutex, and then sleeps, which
lets the mutex go. If the destructor sets the flag and wakes the workers between that check and that
sleep, the worker misses the wake-up and sleeps forever, and the destructor waits for it forever.
The gap is a few instructions long, so it is hit when the worker loses its core just there, as it
does on a machine busy with a build. The textures are small, so a pool often ends while its workers
are only starting.

The pool's code alone, created and ended in a loop with its original destructor, hung within 65 to
2,934 pools in each of 5 runs. With the flag set while holding the mutex it ran 150,000 pools
without one. `ktx` built with the patch below ran 597,888 of the same cooks, under the same loads,
without a hang, where the rate above would have given about four.

Not the cause: the cook's stdin is Ninja's `NUL` and its output goes to Ninja, which reads it; no
two cooks write the same file, since each game's textures go to its own generated folder; and the
stacks were in the encoder, not in a file call.

## Decision

- **The bug is fixed where it is.** `cmake/ports/ktx` is vcpkg's own `ktx` port at the baseline,
  plus `job-pool-kill-flag.patch`, which sets the flag while holding the mutex. Like the Jolt
  overlay (ADR 0048), the presets list it, and an SDK's games use it from the SDK's `cmake/ports`.
  It goes once the baseline has a KTX-Software release whose Basis Universal does the same.
- **Cooks keep every core.** `--threads 1` would have avoided the pool's threads, and the bug, with
  no patch, at no cost to the engine's textures, which are at most 256 pixels square. A game's
  4096-pixel texture would cook about ten times slower.
- **A cook that runs too long fails.** Each cook runs through `cmake/DreamCookTexture.cmake`, which
  also makes the output's folder, the step it replaces, so a build starts no more processes than
  before. A cook that runs past `DREAM_TEXTURE_COOK_TIMEOUT` seconds, 300 by default, is stopped and
  run again, three times in all, and then fails its build step, naming the texture. A cook that fails
  is not run again. 0 waits for as long as it takes. A test, `dream_cook_texture`, checks the three
  cases with commands that finish, fail and hang.

## Consequences

- The build no longer waits forever on a texture cook: the hang is fixed, and any other hang
  becomes a warning and a retry after five minutes.
- vcpkg builds `ktx` again, once, since its port changed.
- A texture that takes more than five minutes to cook on its own needs a larger timeout.
- The `ktx2_etc1s` cooker (`basis-lz`) used the same pool, and is fixed too.
