# 0054. Particle curves

- Status: Accepted
- Date: 2026-11-29

## Context

An emitter's particles change evenly over their life (ADR 0038): from `start_color` to `end_color`
and from their size at birth to `end_size` times it. Most effects don't change evenly. A flame is
yellow at its base, orange, then red, and widest partway up; smoke appears out of nothing, thickens,
then thins away; an explosion flashes white and swells at once; sparks shoot out and then drift.
With only a start and an end, these needed several emitters, or didn't look right.

## Decision

`EmitterDesc` gains four curves over a particle's life, from 0, as it is born, to 1, as it dies:

| Curve | Gives | In place of |
|---|---|---|
| `color_over_life` | Its linear color | `start_color` and `end_color`'s red, green and blue |
| `alpha_over_life` | Its opacity | Their alpha |
| `size_over_life` | Its size, times its size at birth | `end_size` |
| `speed_over_life` | How fast it moves, times its speed | Nothing: it is new |

- A curve is up to 8 keys, each a time and a value, in order of time, with straight lines between
  them; before the first key and after the last, their values hold. A curve with no keys isn't
  used, so every existing effect looks as it did.
- The keys are a fixed array in `EmitterDesc`, not a vector, so an emitter's settings stay a plain
  value, compared and copied without allocating, as the runtime does to see when they change.
- The `cpu` module checks a curve when an emitter is made: at most 8 keys, times from 0 to 1 in
  order, values of 0 or more. It evaluates them as it writes each particle out, and the speed curve
  as it moves them: position moves by velocity times the curve's value, on top of drag and gravity.
- Interfaces hold no implementation, so evaluating a curve lives in the module, as the rest of the
  simulation does.
- Scene files can't nest lists, so a curve is written flat: `size_over_life = [0.0, 1.0, 0.3, 3.0]`
  is (time, value) pairs, and `color_over_life` four numbers a key, a time and a color. The scene
  reader names the setting and says what is wrong: not whole keys, times out of order, or values
  below 0.

The particles sample's flames, sparks, smoke and explosion use curves, and its new picture matches
on the five PC graphics backends; on a Galaxy A57 (Xclipse 550) with Vulkan, and on a Redmi Note
10S (Mali-G76) with Vulkan and OpenGL ES, whose two pictures are identical. The render demo's
campfire keeps its start and end settings, and its picture is unchanged, so its checks still cover
them.

## Consequences

- Effects are shaped with one emitter each, as their artists describe them.
- Nothing changes for emitters without curves; the renderer and its shaders are untouched.
- Curves are straight lines between keys. Smooth curves, curves picked at random per particle, and
  curves over the emitter's cycle, such as its rate rising and falling, aren't done; each would be
  another field of `EmitterDesc`.
- An editor for curves would make them easier to shape than lists of numbers; the editor shows them
  as text for now.
