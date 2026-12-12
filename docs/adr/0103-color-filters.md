# 0103. Filters for color-blind players

- Status: Accepted
- Date: 2026-12-12

## Context

About one man in twelve, and one woman in two hundred, sees fewer colors than the rest, most often
confusing reds with greens. A game that tells ripe from unripe, or a friend from an enemy, by such
colors alone is hard for them. Reviewers and stores ask for a setting, and
[ADR 0102](0102-text-size-and-subtitles.md) left it for last, as it belongs to the picture and not
to the interface.

## Decision

- **A renderer takes a color matrix for the finished frame,** `renderer::Frame::color_filter`,
  applied to the scene and the interface together, in linear colors. The `forward`, `forward_plus`
  and `sprites` renderers do it. The matrix knows nothing of color blindness, so it can serve
  other filters.
- **With a filter, the frame is drawn into an `Rgba8Srgb` target,** and a last pass draws that onto
  the window through the matrix. Tone mapping alone couldn't do it, as the interface, sprites and
  debug lines are drawn after it.
- **Without a filter nothing is added to a frame.** The target exists only while there is one, and
  the pipelines that draw into it, twins of those that draw into the window, are made the first
  time. If any of it can't be made, the renderer logs why and draws without the filter.
- **The runtime's `Renderer::set_color_filter`** takes a `ColorFilter`: protanopia, deuteranopia or
  tritanopia, and a strength from 0 to 1.
  - What these players see comes from the matrices of Machado, Oliveira and Fernandes (2009), made
    for linear colors.
  - What they lose of a color moves to the parts they see: red's loss to green and blue, blue's to
    red and green. Greys stay grey.
  - `simulate` shows the frame as they see it, for a game's makers to check their colors.
- **The settings menu has a row for it,** offered when a game gives its `Renderer` in
  `SettingsMenuParts`, with a strength once a filter is chosen. `preferences.toml` keeps both in its
  `[accessibility]` table.
- **The new `color_vision` sample** has fruit in colors these players confuse, the menu's row and a
  button that simulates. Its checks show the filter for deuteranopia on every backend.

## Consequences

- A game gets the filters by giving its renderer to the settings menu.
- A filter costs a pass over the window and a target its size, four bytes a pixel, and four more for
  depth when HDR is off. The first frame with one may hitch while its pipelines are made.
- It changes every color, so pictures look different to players who see them all, and strong reds
  turn pinkish. A filter helps with colors a game already has. Shapes, symbols and words beside
  colors help every player, and remain the better design.
- The eight bits per channel of the target are read and written once more, which can move a color by
  one step.
- A game with its own copy of the menu's document needs the new rows' ids to offer them.
- A renderer module of a game's own that ignores `color_filter` draws unfiltered.
