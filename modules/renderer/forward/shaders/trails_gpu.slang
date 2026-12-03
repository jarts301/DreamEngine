// trails.slang for the trails of particles moved on the GPU (ADR 0066): each instance a particle's
// trail, its ribbon built in the vertex shader from the particle module's buffer instead of from
// vertices made on the CPU.

#define DREAM_GPU_TRAILS 1
#include "trails.slang"
