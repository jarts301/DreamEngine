// particles.slang for particles moved on the GPU (ADR 0066): each instance is read from the
// storage buffer the particle module's compute shader writes, by the instance's index, instead
// of from instance attributes.

#define DREAM_GPU_PARTICLES 1
#include "particles.slang"
