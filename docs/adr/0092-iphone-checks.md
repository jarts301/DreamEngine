# 0092. iPhone checks

- Status: Accepted
- Date: 2026-12-09

## Context

Rendering features are checked on three Android phones, with Adreno, Mali and Xclipse GPUs, as
well as on PCs. Apple's GPUs had only an M1 Pro: every sample's Metal check matched its reference
there ([ADR 0090](0090-metal.md)), but on an iPhone only Toppler had run
([ADR 0091](0091-metal-first.md)), and no start time had been measured there.

Three things kept the checks off an iPhone:

- **Their pictures can't match the references.** The references are 960x540, which a phone's
  screen never is. A check drew one pixel per window unit, so the iPhone 11 gave 414x896, and in
  portrait, where the samples are framed for landscape.
- **Each needs a provisioning profile.** A profile names one bundle identifier, and each check has
  its own, such as `org.dreamengine.dream_cube_metal_check`.
- **Nothing ran them there,** or brought back what they wrote.

## Decision

- **On iPhones, checks draw at the screen's full resolution**, as games do, and as Android's
  checks always have. `high_pixel_density` is no longer turned off for a compared frame on iOS.
  Every configuration with a phone table now sets `orientation = "landscape"`.
- **A phone's pictures are compared across its backends**, as Android's are: each sample's Metal
  picture against its MoltenVK one, within the same tolerance as the screenshot checks (no more than
  1% of pixels off by more than 24 in a channel). The references stay the PC's.
- **`DREAM_IOS_TEST_APPLICATION_ID`**, set in the environment or the cache, gives every iOS
  package the one bundle identifier a developer's profile names. Each check then installs over the
  one before. Like the other signing settings, it stays out of the repository.
- **`tools/iphone_checks.py` runs them.** It installs each `_metal_check` and `_vulkan_check`
  package over USB with `devicectl`, runs it to its end a few times, copies its capture off the
  phone, and writes a table of results. With `--fresh` it uninstalls the app first, so a start
  runs with Metal's cache empty, which also deletes that app's data on the phone.
- **The runtime logs each start**: once, with the first drawn frame, the time from `App::run` and
  how much of it went to `on_start`. This covers creating the window and the game's loading, but
  not launching the process before `main`.
- **The render targets sample has a `_metal_check`**, as every other sample does, on Macs and
  iPhones.

## Consequences

On an iPhone 11 (A13), in release builds:

- **All 21 samples' Metal and MoltenVK checks run with no errors**, 42 programs, and each sample's
  two pictures match. They are the same to within 9 in most samples. Larger single differences
  are in a few pixels: the render demo's sparks (0.36% of pixels), which differ as much between
  the backends on the M1 Pro; the environment's and forest's bright edges (0.01% or less); and the
  render targets sample (0.02%). The physics demo's check saves no picture.
- **Start times, three runs each after install:**

  | Sample | Metal | MoltenVK |
  |---|---|---|
  | cube, compute, render targets, top-down | 16–22 ms | 20–38 ms |
  | lights, shadows, animation, characters, forest, particles, gpu particles | 44–55 ms | 120–180 ms |
  | input, ui, physics | 55–68 ms | 130–150 ms |
  | environment, materials, render demo | 100–110 ms | 185–210 ms |
  | arcade demo | 300–315 ms | 370–410 ms |
  | Toppler | about 300 ms, 600 ms on its first run | 375–405 ms |

  Metal starts faster in every sample, about 80 ms faster in the 3D feature samples: MoltenVK
  converts each pipeline's SPIR-V to MSL as it is made. Most of Toppler's start is its own
  loading, before its first frame.
- **These starts aren't cold.** Every check shares one bundle identifier and so one Metal cache,
  and samples share most of the renderer's shaders. Only Toppler's first Metal run, at 600 ms, had
  to compile its own. Cold starts need `--fresh`, which wasn't used, so as not to delete Toppler's
  saved progress on the phone.
- **Checks run by hand on a phone over USB**, as Android's do. CI on Apple runners, the next step,
  can run them in the Simulator, whose GPU is the Mac's.
- **Each check installs over the one before**, so with the setting on, the phone's own copy of the
  game named by the profile is replaced too. The setting is meant for a build folder of its own,
  or to be cleared afterwards.
