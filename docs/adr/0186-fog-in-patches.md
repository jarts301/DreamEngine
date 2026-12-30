# 0186. Fog in patches, and in places of its own

- Status: Accepted
- Date: 2026-12-29

## Context

The scene's fog is as thick everywhere at one height ([ADR 0146](0146-fog.md)), and so is the light in it
([ADR 0164](0164-light-in-fog.md)). Real mist gathers and thins, moves with the wind, and lies in
hollows. Horror games live on it.

## Decision

**The scene's `fog` gets `patchiness`,** 0 unless a scene says otherwise, with a `patch_size` and a
`drift`. The shader that fills the fog's boxes makes it thicker and thinner by three sizes of smooth
noise, which on the whole leaves as much fog as before.

**A `fog_patch` is fog in one place:** a ball or a box that thins out toward its edge, on an entity, so it
turns, moves and scales with it. It takes the scene's fog's color and catches the same lights. A `glow`
is light it sends by itself, for ghosts and poison.

**Both are drawn in the boxes that ADR 0164 fills,** by `forward_hd` alone. So glass, particles and the
sky are behind and in front of them as they should be, and shadows cut them. The other renderers draw
the scene's fog even, and no patches.

**The noise is made of whole numbers,** so that every graphics card draws the same, and repeats after 256
patches, so that its place stays exact however long a game runs. It moves by the time that material
shaders read (`Renderer::set_material_time`), so a game that stops that time stops the mist.

**At most 32 patches in view,** the nearest.

## Alternatives

- **Soft particles**, which games can use already, and which phones draw. No light or shadow shows in
  them, and many are needed to look thick.
- **A texture of noise.** It would be a file for each game to have, or a 3D texture, which `rhi` hasn't.
- **Fog that flows around what moves in it.** It takes a simulation. A patch moved by the game does for
  most of it.

## Consequences

- A patch thinner than a box of the view, about half a degree wide, is blurred.
- Patches that move quickly leave a trail for some frames, as lights do.
- Past the fog's `reach`, there are no patches, and the fog is even.
- A place with mist that hides something in `forward_hd` doesn't in other renderers. A game that needs
  it to should not only rely on this.
