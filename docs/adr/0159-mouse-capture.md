# 0159. A mouse that turns the camera

- Status: Accepted
- Date: 2026-12-28

## Context

Games read where the pointer is. A mouse that turns a camera needs how far it moved instead, without
the pointer stopping at the window's edge.

## Decision

`App::set_mouse_captured(true)` hides the pointer and keeps it in the window, and
`InputActions::mouse_moved()` tells how far the mouse went since the last frame, in its own counts.
It is 0 while the mouse isn't captured, so a camera needs no check of its own while a menu is open.

The platform has two optional functions, `supports_mouse_capture` and `set_mouse_captured`, and
`PointerMoved` carries the movement. `sdl3` uses SDL's relative mode, on Windows, Macs and Linux.
Phones have no mouse to capture; there, and in `headless` and `null`, the call does nothing and
`mouse_captured()` stays false.

This isn't a module: it is part of what a window does with its pointer, like the text cursor.

Rejected: binding mouse movement to actions, such as `mouse:move_left`. An action goes from 0 to 1
and lasts, as a stick's does. A mouse has no such limit, and needs no multiplying by time.

## Consequences

- A game lets go of the mouse when it opens a menu, and captures it again after.
- The pointer's position doesn't change while captured.
