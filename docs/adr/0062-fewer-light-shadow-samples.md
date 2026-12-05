# 0062. Fewer samples of lights' shadows on phones

- Status: Accepted
- Date: 2026-12-01

## Context

A shadowed point light cost the Redmi Note 10S (Mali-G76) about 5 ms a frame in the lights sample,
and keeping its shadow from frame to frame (ADR 0061) showed that nearly none of it was drawing the
shadow: it was every pixel the light reaches reading the map. Each such pixel took nine filtered
comparisons, as the sun's cascades do (ADR 0029).

## Decision

`[renderer.shadows] light_samples` is how many filtered comparisons a pixel takes of a spot or point
light's shadow: 9, a texel apart, as before; 4, half a texel apart, each a 2x2 comparison of its
own, so together they cover the same three texels across; or 1. PCs take 9 and phones 4 by default.
The renderer writes the number into the lights' texture header, beside where the shadow views
start, and `filtered_shadow` in `forward.slang` takes it; the sun's cascades keep nine.

## Measurements

The lights sample at full screen with its lantern's shadow, Vulkan, one session each:

| Samples | Galaxy A57 (Xclipse 550), GPU time | Redmi Note 10S (Mali-G76), frame time |
|---|---|---|
| 9 | 10.47 ms | 56.45 ms |
| 4 | 10.16 ms | 56.03 ms |
| 1 | 10.01 ms | 55.41 ms |

On the A57, four samples save 0.31 ms of the 0.6 ms reading the lantern's shadow costs. On the
Redmi, even one sample saves only about 1 ms of the 5 or so, so the number of comparisons is not
what the Mali spends that time on; reading each light's view from the float texture, five texels
for its matrix and square, is the likeliest rest, and is yet to be measured. (ADR 0076 found it:
mostly the registers the lookup needs, and a light index the Mali compiler kept in memory.) The Redmi ran about
4 ms slower in this session than in earlier ones, as phones do when warm; the three rows were
measured one after another.

On a PC, with the sample's picture, four samples change 9 pixels and one sample 64 by more than
the checks allow, along shadow edges, which one sample leaves slightly harder. The phones'
pictures with four, on the Redmi with Vulkan and OpenGL ES, are identical.

## Consequences

- Phones read lights' shadows with less than half the comparisons, which looks the same and saves
  a little; games can choose 1 for more, with slightly harder edges, or 9.
- What a shadowed light costs a Mali phone is still mostly unexplained: finding it, and making the
  light's view cheaper to read, is the next step for lights' shadows on phones.
