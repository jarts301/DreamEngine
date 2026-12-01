# 0060. Shadows from point lights

- Status: Accepted
- Date: 2026-12-01

## Context

Spot lights cast shadows (ADR 0059): each draws its casters into a square of the one shadow map,
below the sun's cascades, with its matrix in the lights' texture. Point lights still lit through
walls. A point light shines every way, so no one perspective view covers it. Cube maps would, but
the graphics interface has no cube depth textures, and a second shadow slot would change every
backend.

## Decision

### Six views in the same map

A point light's shadow is six views, one along each of +X, -X, +Y, -Y, +Z and -Z, each a square
perspective a fraction wider than 90 degrees, so the filtered samples near where two meet stay
inside the one the shader picks. Their squares lie in rows below the spots', as many to a row as
fit.
`PointLight::casts_shadows`, `casts_shadows` in a scene's `point_light`, is off by default.
`[renderer.shadows] point_lights` is how many cast shadows at once, from 0 to 4, 2 by default, and
`point_resolution` each view's size, 0 picking 512 on PCs and 256 on phones. Of the lights in view,
nearest first, the point lights that cast shadows take them in turn, counted in
`FrameStats::point_shadows` and `point_shadows_dropped`.

### Every light's views alike

Spots and point lights now share one form, a shadow view: five texels of the lights' texture each,
its matrix's columns, then its square's corner and size in texels. The header's spare texel says
where the views start, and each light's last texel its first view plus one. So the shader no longer
works out where a square lies from the layout, and one function, `light_shadow`, reads a spot's one
view or, for a point light, the one of its six the point lies along: the axis along which it is
farthest from the light. The shadow pass draws each view the same way, culled against what that
view sees, so each of a point light's views draws only the casters on its side.

### The sample

The lights sample gains a lantern, a shadowed point light inside the ring of pillars, behind the
front one, whose shadow stretches out across the dark ground toward the camera. Its picture
matches on the five PC graphics backends and WARP; on a Galaxy A57 (Xclipse 550) with Vulkan, and
on a Redmi Note 10S (Mali-G76) with Vulkan and OpenGL ES, whose two pictures are identical.

## Consequences

- Lamps, torches carried by characters and fires light a room without lighting through its walls.
- Measured in the lights sample at full screen, with the lantern's shadows against without: 0.81
  ms more GPU time a frame on the A57 (10.39 against 9.58 ms), and 5.2 ms more frame time on the
  Redmi (51.8 against 46.6 ms), whose Mali reports no GPU time. Point light shadows are the dearest
  shadows on phones: six passes over the casters, and every pixel in the light's reach reading the
  map. Games choose which lights cast them; the guide gives these costs and suggests spots, which
  draw once, where a light needn't shine every way.
- The shadow map grows by the point lights' rows whether or not a light uses them: 4 MB on phones
  and 16 MB on PCs at the defaults, unless `point_lights = 0`.
- On the Redmi with OpenGL ES, reading the window back for a screenshot sometimes failed with an
  out-of-memory error from the driver, and succeeded when tried again; drawing was not affected.
- Shadows are drawn again every frame, even when nothing in a light's reach moved; keeping them is
  the next step.
