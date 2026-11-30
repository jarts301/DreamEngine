# 0056. Particle effect files

- Status: Accepted
- Date: 2026-11-29

## Context

An effect such as a campfire is several emitters and a light (ADR 0038): flames, sparks and smoke
on child entities of one, each with a dozen settings. Written into a scene, it had to be copied into
every scene that wanted a campfire, and a change made in one copy didn't reach the others. The
particles sample and the render demo each had their own campfire, and they had already drifted
apart.

## Decision

### The file

An effect is a TOML file ending in `.effect`:

- `[emitters.<name>]` tables, each taking exactly the settings of a scene's `particle_emitter`, and
  a `position` from the effect's middle;
- an optional `[light]`: a point light's color, intensity, range and position.

`ParticleEffectAsset` is loaded through the AssetManager, whose loader Particles::initialize
registers. Each emitter is read by the same function as the scene component, so the settings,
their checks and their messages are one; an error names the file and the emitter. Textures it names
are loaded with it. A file with no emitters, or a table or setting it doesn't know, fails to load.

### Using it

A scene's `particle_effect` component names the file, with `emitting` and `time_scale` for all its
emitters. Loading it makes the effect's emitters, and its light, children of the entity, named
after them and placed from it, so they follow it and code finds them by name. `ParticleEffect`
keeps the children it made and the effect's version they came from.

### Hot reloading

The AssetManager reloads a file that changes while the game runs and raises the asset's version
(ADR 0025). Particles::update finds effects built from an older version and makes their children
again, so saving an effect file shows the change in every scene using it, which is how effects are
tuned.

### The build

The asset database (ADR 0047) reads `.effect` files for the `assets:/` paths they name, as it does
scenes, so a missing texture fails the build.

### The samples

`samples/assets_3d/effects/campfire.effect` is the particles sample's campfire, with its curves and
flipbook flames (ADR 0054, 0055), and both the particles sample and the render demo use it. The
particles sample's picture is the same to the pixel as when its campfire was written in the scene,
on the five PC graphics backends, a Galaxy A57 and a Redmi Note 10S. The render demo's campfire now
has the flipbook flames and smoke rising out of them, and its reference picture is new.

## Consequences

- An effect is made once and used anywhere, and tuned while the game runs.
- Children made from an effect are made again on reload, so changes a game made to them in code are
  lost then; a game that changes an effect's emitters keeps doing so after reloads.
- An effect is a group of emitters and a light. Sounds, other lights, effects within effects and an
  editor for effects aren't done; each would be another table of the file, or another tool.
