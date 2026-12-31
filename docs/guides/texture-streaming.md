# Texture streaming

Large textures fill a graphics card fast. With texture streaming, each is in memory only as sharp as the camera
sees it: whole on the wall in front of the player, and small on the one at the end of the hall.

## Turning it on

List the module, with a `texture_decoder` that reads your cooked textures:

```toml
[modules.windows]
texture_decoder = ["ktx", "null"]
texture_streaming = ["mips", "null"]
```

Nothing changes in models, scenes or code. The log says "Models' cooked textures are streamed" at the start.

## Settings

All are optional:

```toml
[texture_streaming]
budget_mb = 0       # What the textures may take, or 0 for half of the card's memory.
smallest = 256      # The longer side of the version that is always there, at least.
sharpness = 1.0     # 2 asks for textures twice as sharp, and 0.5 for half.
keep_whole = []     # Models whose textures aren't streamed: ["models/hero.glb"].
wait = false        # Waits for each change, for pictures that must always be the same.
```

With `budget_mb = 0`, the textures get less than half when the rest of the game, or other programs, need the
memory. Where the card doesn't say how much it has, such as on phones, they get 512 MB.

## Making textures for it

- **Use sides that are powers of two,** such as 2048x2048 or 4096x2048. Others may load whole.
- **Have the build cook them,** as it does by default. A PNG that isn't cooked loads whole. See
  [Materials](materials.md).
- **Keep the scale even within a part.** The engine works out one number for each part: how much of the texture a meter shows.
  Where a small detail has far more texture than the rest, make it a part, with a material of its own.
- **A palette is fine.** Parts that show one place of a texture get it whole.
- **Shaders that repeat a texture** in their own way ([Material shaders](material-shaders.md)) need sharper ones than
  the engine knows of. Raise `sharpness`, or name the model in `keep_whole`.

What a texture takes on the card, with all its levels:

| Size | One texture | Color, normal and roughness |
|---|---|---|
| 1024x1024 | 1.3 MB | 4 MB |
| 2048x2048 | 5.3 MB | 16 MB |
| 4096x4096 | 21 MB | 64 MB |

## Seeing what it does

`Renderer::streamed_textures()` gives a report, or null when nothing is streamed:

```cpp
if (const runtime::StreamedTextures* streamed = m_renderer.streamed_textures()) {
    const texture_streaming::Report report = streamed->report();
    // report.bytes, report.wanted_bytes, report.levels_short, report.loading
}
```

When `levels_short` is over 0, the view needs more than fits, and all textures are that many levels blurrier. Use
smaller textures, fewer of them, or a larger budget. The profiler shows the size too, as "Streamed textures MB".

## What isn't streamed

Sprites, the interface, decals, particles and skies load whole. So do images inside a `.glb` that weren't cooked.

`samples/texture_streaming` is a hall to walk through, with a budget of 90 KB, as the samples' textures are tiny. The log tells
what they take. [ADR 0195](../adr/0195-texture-streaming.md) records the design.
