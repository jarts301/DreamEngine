# 0166. Color grading

- Status: Accepted
- Date: 2026-12-29

## Context

Films and games set a mood by changing the colors of the finished picture: colder and paler for one
place, warmer for the next. The tone mapping pass ([ADR 0028](0028-hdr-and-tone-mapping.md)) already
goes over every pixel once, and that ADR left room for a color table in it.

## Decision

**`Frame::grading`, a `ColorGrading`**, in the renderer's interface, and a component of the same name
in the runtime. `forward_hd` applies it as it tone maps, in this order:

1. On the scene's light: `exposure`, in stops, and white balance from `temperature` and `tint`.
2. On the colors the screen shows, after the tone curve: `lift`, `gamma` and `gain` for the dark,
   middle and bright parts, `contrast` and `saturation`.
3. Last, a **color table**: an image that says which color to show in place of each. An artist grades
   a screenshot in any image editor, does the same to a table that changes nothing, and gives the
   result to the game. It is a strip of N squares of N by N, such as 1024 by 32.

A game may change any of it each frame, so a change from one area's look to the next is a few numbers
moved over a second. The interface, sprites and debug lines keep their colors, as they aren't tone
mapped either.

The table is a `DataTextureAsset` ([ADR 0165](0165-decals-and-light-patterns.md)): compressing it
would shift every color in the game.

## Alternatives

- **Only the table.** One read, and it can do almost all the rest. But it holds no light brighter
  than white, and a game couldn't change a single setting while it runs.
- **The `.cube` files** that film tools write. They are text of up to megabytes that would need a
  reader; most tools save an image too.
- **A grading pass of its own**: another full-screen pass for what a few lines in this one do.

## Consequences

- One grading for the whole view, not one for each place in it.
- It is one more read of a texture with a table, twice for the blending between squares, and only a
  few sums without.
- Without a `ColorGrading`, colors stay exactly as they were.
- `Quality` has no setting for it: it is part of how the game looks, and costs little.
