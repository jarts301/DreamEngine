# 0195. Textures as sharp as the view needs

- Status: Accepted
- Date: 2026-12-31

## Context

A wall with 4096x4096 textures for its color, its bumps and its roughness takes 64 MB on the graphics card. A few
rooms of such walls fill the 4 GB of the oldest card the engine aims at. Then the system moves textures back and forth
over the bus, and the game stutters. Yet only the wall in front of the camera shows that much: one across the
room looks the same with a sixteenth of it.

Cooked textures already hold every smaller version of themselves, the levels, and the graphics card picks the one that
fits each pixel. The large ones just don't need to be in memory when nothing is close enough to show them.

## Decision

**An interface, `texture_streaming`, decides how sharp each texture is.** It is told what a texture takes, how many of
its texels the view could show, and how much memory there is. It answers with changes: this texture, from that level on.
It reads and creates nothing itself, so another module needs only to decide.

- `mips` has each texture just sharp enough for a texel per pixel. While all fit, nothing is taken away, as the player
  may turn back. Without room, it takes back what the view doesn't need, longest unneeded first. If what the
  view needs still doesn't fit, all become blurrier together, one level at a time, and those out of view one more.
  They become sharper again only once that fits in nine tenths of the budget, so they don't go back and forth.
- `null` streams nothing, and textures load whole, as in a project that doesn't list the interface.

**The runtime does the work, in `StreamedTextures`.** A model loads with only the small version of each texture, which
stays for as long as the model does, so there is always something to draw. A thread reads and decodes sharper ones.
Between two frames, at most one of them goes to the card and takes the small one's place in the materials. It is a texture
of its own, so no renderer or graphics API had to change.

**How sharp a part's textures must be** comes from its distance to the camera, the lens, its size, and how much of the
texture a meter of its surface shows, which is worked out once as the model loads. Parts out of view count too, but after
those in view: the player may turn.

**Only the bytes needed are read.** A KTX2 file has its smallest level first, so the start of the file is enough for all
but the largest. `texture_decoder` gets two optional functions, `levels` and `decode_from`, which `ktx` has. `Platform`,
`AssetSource` and the archives read a part of a file. By default they read all of it and cut, so modules outside
the engine go on working.

**What it streams:** the cooked textures of models and plants whose sides are whole blocks of four pixels. All else loads
whole: sprites, the interface, decals, particles, skies, images that aren't cooked, and models in
`[texture_streaming] keep_whole`.

## Alternatives

- **Textures that the graphics card holds in part,** which all PC graphics APIs offer in some form ("sparse" or
  "tiled"). No second small copy, and a wall seen at a slant can have only its near end sharp. It needs far more in
  each backend, isn't on every card, and is slow on some. The interface wouldn't have to change for it.
- **Asking the graphics card what it sampled.** Exact, also for shaders that repeat a texture in their own way. It
  comes frames late, and costs every pixel something. The distance costs nearly nothing, and `sharpness` is there for
  what it gets wrong.
- **Whole textures, in and out with their area.** `level_streaming` does that already. It doesn't help in one large room.

## Consequences

- In the `texture_streaming` sample, the picture is the same to the last bit as with whole textures. The engine has no
  large textures to show the savings with, as a person has to make those.
- The small version stays beside the sharper one: at the default 256 pixels, 85 KB more for each texture.
- A texture is blurry for a moment when it comes into view for the first time, such as after a jump of the camera. A level
  that loads behind a door asks for its textures as soon as it is there, so they are often in place by the time it opens.
- One very large texture still goes to the card in one step
  ([ADR 0170](0170-loading-in-the-background.md) left that for here). It now happens only when something is near enough,
  and one a frame. Splitting it would need functions that `rhi` doesn't have.
- The first load still reads a texture's whole file, and decodes only the small version.
- Tools that change a file while the game runs load its model again, as before, and its textures are streamed anew.
