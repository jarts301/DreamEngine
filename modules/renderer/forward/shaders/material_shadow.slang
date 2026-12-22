// forward.slang drawn into the shadow map, for a game's material shader that moves its vertices or
// cuts holes (ADR 0143). Compiled only for material shaders; the rest have shadow.slang.

#define DREAM_MATERIAL_SHADOW 1
#include "forward.slang"
