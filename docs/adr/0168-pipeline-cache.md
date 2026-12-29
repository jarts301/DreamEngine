# 0168. Pipelines kept between runs

- Status: Accepted
- Date: 2026-12-29

## Context

A graphics driver compiles each pipeline's shaders again for its card. With `forward_hd` and a game's
own material shaders ([ADR 0143](0143-material-shaders.md)) there are many pipelines, and
those first needed in the middle of play can show as a pause. Most drivers keep what they compiled,
but not all do, nor for as long, and players see it after each update of the driver or the game.

## Decision

**Two optional functions of `rhi::Device`**: `use_pipeline_cache`, which takes the bytes kept from an
earlier run, and `pipeline_cache`, which gives those for the next. `vulkan` does it with a
`VkPipelineCache` and `directx12` with an `ID3D12PipelineLibrary`, where each pipeline is named by a
digest of its shaders and state. In the others the driver, or Metal, does it by itself, and their API
has nothing for it or little, so they return false.

**The runtime keeps the file** when the project asks for it:

```toml
[rhi]
pipeline_cache = true
```

It is `cache/pipelines.spv` or `cache/pipelines.dxbc` in the player's folder. The app reads it before
the game starts, and writes it when the game ends or goes to the background, if there is more to
keep. A digest at its start tells a file that isn't whole, as drivers trust what they are given. The
drivers themselves leave aside what another card or version made.

## Alternatives

- **On by default.** It writes a file into the player's folder, which games already released don't
  expect, so a game turns it on.
- **Shipping the file with the game.** It holds for one card with one version of its driver.
- **A module.** What is kept is the device's own, so it would need the same two functions, and there
  is only one way to keep a file.

## Consequences

- Any number of older versions' pipelines stay in the file, until it passes 64 MB and starts again.
- A game that crashes keeps nothing from that run.
- The driver may already keep them too, and then this gains little: on the PC it was made on, with an
  NVIDIA RTX 5080, `graphics_hd` starts as fast without it. It wasn't measured with other makers'
  drivers yet. The guide says how to.
