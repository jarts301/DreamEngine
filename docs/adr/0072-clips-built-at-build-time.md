# 0072. Clips built at build time

- Status: Accepted
- Date: 2026-12-03

## Context

`runtime::Animation` builds every model's clips in the animation module the first time the model
is animated (ADR 0036). With `ozz`, that runs ozz's offline `AnimationBuilder` on every clip's
keys, which exporters bake one a frame: a character of 65 joints with 23 clips, as a game's might
be, has about 130,000 keys. Building those took about 90 ms in a debug build on the PC, and more on
a phone, in the frame the character first appears. ADR 0036 left building clips at build time,
as levels of detail are (ADR 0042), for later.

ozz also has an offline optimizer that leaves out keys that change little, meant to be run at
build time as it is slow, and an archive form for built animations.

## Decision

### Cooking in the animation module

`AnimationSystem` gains:

- `cooked_format()`: the name and version of the form the module cooks clips into, or empty;
- `cook_clip(skeleton, desc, options)`: the clip built as `create_clip` builds it, in that form;
- `create_cooked_clip(skeleton, bytes)`: a clip from what `cook_clip` made.

`ozz` cooks a clip into ozz's archive of the built animation, "ozz-animation 0.17 archive 1",
after the signature of the skeleton it was cooked for and the archive's size and hash. The
archive is checked before ozz reads it, as ozz doesn't notice one cut short. A clip cooked for
another skeleton, even of as many joints, is refused. `null` has no cooked form.

`CookOptions::tolerance` runs ozz's `AnimationOptimizer` first, leaving out keys that move no
joint, nor a point 10 cm out from it, by more than the tolerance. At 0, the default, the
optimizer isn't run: it judges keys by its own interpolation, not the one clips play with, so
even at 0 it moved the characters sample's planted feet, from 0.08 mm a frame to 0.25 mm, and to
0.37 mm at 1 mm. Every key is kept, and a cooked clip poses exactly as one built at load.

### The model cook tool

`dream_model_cook` takes a fifth argument, the `.clips` file to write. It builds each of the
model's clips with the animation module the game lists first for the platform, and writes them
with the model's size and FNV-1a hash and the module's form. It compiles the `ozz` and `null`
modules from their sources, as it does the mesh simplifiers. The `dream-model-cook` port, version
4, now depends on `ozz-animation`. `dream_add_game` cooks every `.glb` into both files, and the
asset database lists the `.clips` beside the `.lods` as files the model needs.

`[clips] cook = false`, no animation module listed, one with no cooked form, or a model without
clips, makes an empty file, which the runtime ignores. A clip the module can't build is left
uncooked, for the runtime to report as it builds it.

### At run time, with a way back

The model loader reads the `.clips` beside a model and keeps each clip's bytes in
`ModelClip::cooked` and their form in `cooked_clip_format`, when the file was made from this model
as it is. `Animation` reads cooked clips when their form is its module's, and builds any it
can't read from their keys, with a warning, as before. A model edited and reloaded, or a game
whose module isn't the one the build cooked with, builds its clips as it loads.

The keys stay in `ModelClip::tracks`: root motion samples the root's keys itself (ADR 0068).

### A faster hash

Checking a model's hash, byte by byte, took a phone several milliseconds for a model of a few
megabytes. The `.lods`, `.clips` and cooked clips now hash with FNV-1a's steps eight bytes at a
time, then byte by byte for the rest. Each step maps hashes one to one, so files of the same size
that differ in any word still hash differently. Cooked levels of detail go to version 2, so files
made with the old hash are made again.

## Checks

- A module test cooks a clip of the arm skeleton at 1 mm into fewer bytes than every key takes,
  poses it as its keys say, and with every key kept poses it exactly as one built at load. It
  refuses the clip for another skeleton of as many joints, cut in half, or empty.
- Runtime tests read a `.clips` file back as written, and refuse one with another magic, version,
  model size or hash, clip names or count, or bytes left over, leaving the model as it was.
  `Animation` reads clips cooked in its module's form, builds those cooked in another's, and builds
  a clip whose bytes it can't read, with a warning. `[clips]` settings out of range are refused.
- The asset database lists a model's `.clips` beside its `.lods`.
- The characters sample's walker cooks to 21,452 bytes with every key, or 7,667 at 1 mm, beside a
  67 KB model. A planted foot slides 0.08 mm a frame built at load and cooked with every key, and
  0.37 mm cooked at 1 mm.
- The characters, animation and render demo pictures match on Vulkan, Direct3D 11 and 12, OpenGL,
  OpenGL ES and WARP, unchanged.
- A walker of 65 joints with 23 clips, 2.45 MB, in a crowd of 100: building its clips at load took
  86 to 95 ms in a debug build on the PC, and reading them cooked about 1.8 ms. The `.clips` is
  1.24 MB with every key, 737 KB at 1 mm. Release builds on phones, Vulkan, built at load, cooked
  with every key and at 1 mm alternated three times in one session:

  | Phone | Built at load | Cooked, every key | Cooked, 1 mm | Worst frame's CPU work |
  |---|---|---|---|---|
  | Galaxy A52s | 20 ms | 3.7 ms read, 0.7 ms built | 3.0 ms read, 0.45 ms built | 28 → 8–9 ms |
  | Redmi Note 10S | 38–42 ms | 7–11 ms read, 1.3 ms built | 6–9.5 ms read, 0.9 ms built | 62 → 25–33 ms |

  Before the faster hash, reading took 6.5 ms on the A52s and 14 to 20 ms on the Redmi. The mean
  frame's CPU work, 3.7 and 7.4 ms, didn't change. No run logged an error or a warning.
- The characters and animation samples' pictures on the A52s and the Redmi, with Vulkan and
  OpenGL ES, show the walkers posed as on the PC.

## Consequences

- A character's first frame no longer builds its clips: most of what is left is reading the file
  and checking its hash, which scale with the model's size.
- A game ships each clip twice: its keys in the model, for root motion and for building it if the
  cooked form can't be used, and built in the `.clips`. With every key kept the `.clips` is about
  half the model's size for a character that is mostly animation.
- A game can trade exactness for size with `[clips] tolerance`, at the cost of feet that slide a
  little more; the default keeps every key.
- The cooked form is the module's and its ozz version's: a game built with one module, or one
  ozz version, and run with another builds its clips at load, as before. A new ozz archive version
  changes the form's name.
- The model cook tool now builds ozz, making the host tool's first build longer.
