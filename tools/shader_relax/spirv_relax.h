#pragma once

// Turns a SPIR-V module's 16-bit floats into 32-bit ones marked RelaxedPrecision (ADR 0078).
//
// Shaders write math that may run at lower precision with Slang's `half`, which Slang compiles to
// true 16-bit floats. Those need an optional Vulkan feature, and OpenGL ES's shaders can't have
// them at all. Rewritten, every value that was a half is an ordinary float that the driver may
// compute at 16 bits: Mali GPUs do, at about twice the rate and in half the registers; SPIRV-Cross
// writes those values as mediump for OpenGL ES; desktop drivers ignore the mark.
//
// Only the C++ standard library, so vcpkg can build it quickly for the build machine.

#include <cstdint>
#include <string>
#include <vector>

namespace dream::shader_relax {

struct RelaxResult {
    // The rewritten module. Unchanged when it had no 16-bit floats.
    std::vector<std::uint32_t> words;
    // How many values were marked RelaxedPrecision.
    std::uint32_t relaxed = 0;
    // Why the module couldn't be rewritten; empty when it could.
    std::string error;
};

// 16-bit floats in a shader's inputs, outputs or buffers are refused: they would change the
// layout other stages and the CPU agree on.
RelaxResult relax(const std::vector<std::uint32_t>& module);

} // namespace dream::shader_relax
