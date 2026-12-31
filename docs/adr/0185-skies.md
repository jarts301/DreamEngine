# 0185. Skies worked out from where the sun is

- Status: Accepted
- Date: 2026-12-29

## Context

The scene is lit from an image of its surroundings ([ADR 0040](0040-environment-lighting-and-bloom.md)),
which is also its sky. An image has one hour and one weather. When the sun moves, the image, the
sun's color and the fog's all have to be changed by hand, and they rarely agree.

## Decision

**An interface, `sky`,** tells what light comes from any direction, and how the sun looks, for some air
and a place of the sun.

- `atmosphere` adds up how the air scatters sunlight: the air itself, haze and ozone. The first
  scattering is worked out along each line of sight, and all later ones are taken as alike from every
  side, after Hillaire (2020). It gives blue days, red sunsets and the blue after them, without a
  picture or a table made beforehand.
- `null` is a gray sky and a white sun.

**It gives light by direction and not a picture,** so a module knows nothing of how the renderer keeps
its surroundings.

**In the runtime, `Skies` makes it into the environment that there was already.** A `sky` component takes
the world's first directional light as the sun. `Skies` paints the image, blurs it as it does one from
a file, and puts it on the same entity as an `EnvironmentLight`. So every renderer draws it, on phones
too, and surfaces reflect it. It also gives the light the sun's color through the air and, when asked,
the fog the horizon's.

**It is made on another thread,** when the sun has moved by a fifth of a degree or the air has changed.
Until then, the one before shows. Only a world's first sky is waited for. A few threads of `Skies`' own
share the work, and not the frame's, whose jobs would wait behind it. On one thread, a debug build took
over a second a sky, and the light trailed behind the sun.

**The sun's disc is drawn by the sky's shader,** as it is far smaller than a texel of the image. An
environment from a file has none, and is drawn as before.

**Light is measured against the sun straight overhead on a clear day,** which is white, and 1. A game sets
one `intensity`, the light's, and the sky follows it.

## Alternatives

- **Working the sky out on the graphics card each frame**, as many engines do. The light on surfaces
  needs the blurred levels as well, on six graphics APIs and on phones. A sky changes slowly, so once
  now and then is enough.
- **A simple formula for the colors**, such as Preetham's or Hosek and Wilkie's. They end at the
  horizon, and have no dusk.
- **Setting the exposure too**, as eyes and cameras do. How dark a night looks is the game's choice, with
  `color_grading`.

## Consequences

- The sky's image is 256 by 128, like others, so its horizon is soft by a degree and a half. Hills or
  fog hide it.
- No clouds, stars or moon: those are pictures, which a person makes.
- A sky changes in small steps. When the sun moves quickly, they show.
- The air is the Earth's. Its colors aren't settings.
