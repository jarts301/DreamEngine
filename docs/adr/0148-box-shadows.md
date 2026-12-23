# 0148. Box shadows in RmlUi's interfaces

- Status: Accepted
- Date: 2026-12-23

## Context

An element with a `box-shadow` turned into a white box, and its background was drawn a second time at
the screen's top left. RmlUi draws a box with its shadow into a layer, saves that as a texture and
draws the texture from then on. The `rmlui` module had no layers ([ADR 0012](0012-audio-and-ui.md)),
so the box drawn there went to the screen and the texture was missing.

The interface reaches the renderer as one list of triangles for the window, on every graphics API.
Real layers would need render targets, copies and blur shaders in the renderer interface and each of
its modules.

## Decision

The `rmlui` module keeps a layer as **the triangles drawn into it**. Saving the layer as a texture
keeps them, and drawing that texture draws them again where it goes, with the element's transform and
clipping. Nothing changes outside the module.

- **An outer shadow is cut to what is outside its box**, as triangles, once, when RmlUi makes it.
  A see-through box so doesn't show its shadow through itself.
- **A blurred shadow is a box whose edge fades out** through rings of vertices that follow a blur's
  curve, over the width that `box-shadow` asks for. It is near to a blurred picture, not equal to it:
  most of all where the blur is wide beside the box's rounded corners.
- **A blurred inner shadow (`inset`) keeps a hard edge.**

## Consequences

- `box-shadow` works in menus and panels, also on turned elements, with no new draw state: a
  shadowed box is a few more triangles in the same list.
- RmlUi makes a shadow again when the element's size or colors change, so one that is animated costs
  more than one that moves or turns.
- `markup` still ignores `box-shadow`, as it does the properties it doesn't know.
- **Still not supported by `rmlui`**: `filter`, `backdrop-filter`, `mask-image` and gradients made by
  shaders. Elements that ask for them are drawn without.
- **Transforms work**, which ADR 0012 said they didn't, with these limits:
  - Pictures and text on an element tilted in perspective bend along its diagonal, as only its
    corners are worked out in perspective.
  - `overflow` clips to an upright rectangle around a turned element, and never to rounded corners.
  - An element turned past its edge shows its front mirrored, as RmlUi has no `backface-visibility`.
    To flip a flat card, turn its front to 90 degrees and then its back from there to 0, with
    transitions of which the second has a delay.

## Not done

- **Correct perspective and exact clipping for tilted elements.** Vertices would carry their depth to
  the shader, and triangles would be cut to the element's outline. Toppler Valley, which asked, makes
  its cards as 3D models, which the 3D renderer already tilts and lights.

## What was checked

- Tests of the shapes, and of a hard, a soft and a turned shadow, drawn the first time and again.
- A page of 18 boxes with hard, soft, glowing and inner shadows, flat, turned and tilted: Vulkan,
  Direct3D 12, Direct3D 11, OpenGL and OpenGL ES on a PC draw it the same.
- The `ui` sample's panels, which now have a shadow, in its picture on the five APIs.
- A Galaxy A52s and a Redmi Note 10S with Vulkan draw them too. Three rounds of 900 frames of the `ui`
  sample's settings, in turns with and without the panel's shadow:

| Median frame | Without | With the shadow |
|---|---|---|
| Galaxy A52s, GPU | 7.92 to 7.93 ms | 8.00 to 8.04 ms |
| Redmi Note 10S, whole frame | 19.3 to 20.0 ms | 19.7 to 20.0 ms |

Not checked: Metal, which needs a Mac. No shader changed.
