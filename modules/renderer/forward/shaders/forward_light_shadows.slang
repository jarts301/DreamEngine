// forward.slang with spot and point lights' shadows read (ADR 0063). The renderer draws
// with it only in frames where a light's shadow is in view: on a Mali GPU, the shader with
// that code is slower for every pixel, even where no light casts one.

#define DREAM_LIGHT_SHADOWS 1
#include "forward.slang"
