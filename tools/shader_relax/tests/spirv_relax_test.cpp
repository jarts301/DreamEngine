// The shader relax tool's rewrite, on small modules written word by word (ADR 0078).

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "spirv_relax.h"

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace {

using dream::shader_relax::relax;
using dream::shader_relax::RelaxResult;

constexpr std::uint32_t op_capability = 17;
constexpr std::uint32_t op_decorate = 71;
constexpr std::uint32_t op_type_float = 22;
constexpr std::uint32_t op_type_vector = 23;
constexpr std::uint32_t op_constant = 43;
constexpr std::uint32_t op_copy_object = 83;
constexpr std::uint32_t op_f_convert = 115;

struct Module {
    std::vector<std::uint32_t> words{0x07230203, 0x00010300, 0, 40, 0};

    void add(std::uint32_t opcode, std::initializer_list<std::uint32_t> operands) {
        words.push_back(static_cast<std::uint32_t>(operands.size() + 1) << 16 | opcode);
        words.insert(words.end(), operands);
    }
};

struct Found {
    std::uint32_t opcode;
    std::vector<std::uint32_t> operands;
};

std::vector<Found> instructions(const std::vector<std::uint32_t>& words) {
    std::vector<Found> found;
    for (std::size_t at = 5; at < words.size();) {
        const std::uint32_t count = words[at] >> 16;
        found.push_back({words[at] & 0xffffu, {words.begin() + static_cast<std::ptrdiff_t>(at + 1),
                                               words.begin() + static_cast<std::ptrdiff_t>(at + count)}});
        at += count;
    }
    return found;
}

std::size_t count_of(const std::vector<Found>& found, std::uint32_t opcode) {
    std::size_t count = 0;
    for (const Found& instruction : found) {
        count += instruction.opcode == opcode ? 1 : 0;
    }
    return count;
}

bool relaxed(const std::vector<Found>& found, std::uint32_t id) {
    for (const Found& instruction : found) {
        if (instruction.opcode == op_decorate && instruction.operands[0] == id &&
            instruction.operands[1] == 0) {
            return true;
        }
    }
    return false;
}

// A function that keeps a vec3 of halves in a variable, converts it to floats, and multiplies it.
Module half_module() {
    Module module;
    module.add(op_capability, {1});     // Shader
    module.add(op_capability, {9});     // Float16
    module.add(14, {0, 1});             // OpMemoryModel Logical GLSL450
    module.add(5, {4, 0x00000076});     // OpName %4 "v"
    module.add(19, {1});                // %1 = OpTypeVoid
    module.add(op_type_float, {2, 32}); // %2 = float
    module.add(op_type_float, {3, 16}); // %3 = half
    module.add(op_type_vector, {4, 3, 3});  // %4 = vec3 of halves
    module.add(op_type_vector, {5, 2, 3});  // %5 = vec3 of floats
    module.add(33, {6, 1});                 // %6 = OpTypeFunction %1
    module.add(32, {7, 7, 4});              // %7 = OpTypePointer Function %4
    module.add(op_constant, {3, 8, 0x3c00}); // %8 = 1.0 as a half
    module.add(54, {1, 9, 0, 6});            // %9 = OpFunction
    module.add(248, {10});                   // OpLabel
    module.add(59, {7, 11, 7});              // %11 = OpVariable Function
    module.add(80, {4, 12, 8, 8, 8});        // %12 = OpCompositeConstruct
    module.add(62, {11, 12});                // OpStore
    module.add(61, {4, 13, 11});             // %13 = OpLoad
    module.add(op_f_convert, {5, 14, 13});   // %14 = OpFConvert to floats
    module.add(133, {4, 15, 13, 13});        // %15 = OpFMul of halves
    module.add(253, {});                     // OpReturn
    module.add(56, {});                      // OpFunctionEnd
    return module;
}

} // namespace

TEST_CASE("a shader without halves is left as it is") {
    Module module;
    module.add(op_capability, {1});
    module.add(op_type_float, {2, 32});
    module.add(op_constant, {2, 3, 0x3f800000});
    const RelaxResult result = relax(module.words);
    CHECK(result.error.empty());
    CHECK(result.words == module.words);
    CHECK(result.relaxed == 0);
}

TEST_CASE("halves become floats marked RelaxedPrecision") {
    const RelaxResult result = relax(half_module().words);
    REQUIRE(result.error.empty());
    const std::vector<Found> found = instructions(result.words);

    // No 16-bit floats are left, nor the capability for them, and the two vec3 types are one.
    CHECK(count_of(found, op_type_float) == 1);
    CHECK(count_of(found, op_type_vector) == 1);
    for (const Found& instruction : found) {
        if (instruction.opcode == op_capability) {
            CHECK(instruction.operands[0] != 9);
        }
        if (instruction.opcode == op_type_float) {
            CHECK(instruction.operands[1] == 32);
        }
        // The half 1.0 is the float 1.0.
        if (instruction.opcode == op_constant) {
            CHECK(instruction.operands[0] == 2);
            CHECK(instruction.operands[2] == 0x3f800000);
        }
    }
    // The conversion between them is a copy now.
    CHECK(count_of(found, op_f_convert) == 0);
    CHECK(count_of(found, op_copy_object) == 1);

    // What was computed in halves, the variable that held them, and the float copied from them,
    // which holds no more precision, are relaxed; the constant, which is exact, is not.
    CHECK(relaxed(found, 11));
    CHECK(relaxed(found, 12));
    CHECK(relaxed(found, 13));
    CHECK(relaxed(found, 14));
    CHECK(relaxed(found, 15));
    CHECK_FALSE(relaxed(found, 8));
    CHECK(result.relaxed == 5);

    // Every result names a type the module still declares.
    for (const Found& instruction : found) {
        if (instruction.opcode == 80 || instruction.opcode == 61 || instruction.opcode == 133 ||
            instruction.opcode == op_copy_object) {
            const std::uint32_t type = instruction.operands[0];
            bool declared = false;
            for (const Found& other : found) {
                declared = declared || (other.opcode == op_type_vector && other.operands[0] == type);
            }
            CHECK(declared);
        }
    }
}

TEST_CASE("the decorations come before the first type") {
    const RelaxResult result = relax(half_module().words);
    const std::vector<Found> found = instructions(result.words);
    bool seen_type = false;
    for (const Found& instruction : found) {
        seen_type = seen_type || (instruction.opcode >= 19 && instruction.opcode <= 39);
        if (instruction.opcode == op_decorate) {
            CHECK_FALSE(seen_type);
        }
    }
}

TEST_CASE("halves in a shader's inputs, outputs or resources are refused") {
    Module module;
    module.add(op_capability, {9});
    module.add(op_type_float, {2, 16});
    module.add(32, {3, 1, 2}); // OpTypePointer Input %2
    CHECK_FALSE(relax(module.words).error.empty());
}

TEST_CASE("half constants keep their values") {
    Module module;
    module.add(op_type_float, {2, 32});
    module.add(op_type_float, {3, 16});
    module.add(op_constant, {3, 4, 0xc000}); // -2.0
    module.add(op_constant, {3, 5, 0x3555}); // About 1/3.
    module.add(op_constant, {3, 6, 0x0001}); // The smallest subnormal, 2^-24.
    const std::vector<Found> found = instructions(relax(module.words).words);
    std::vector<std::uint32_t> bits;
    for (const Found& instruction : found) {
        if (instruction.opcode == op_constant) {
            bits.push_back(instruction.operands[2]);
        }
    }
    REQUIRE(bits.size() == 3);
    CHECK(bits[0] == 0xc0000000);
    CHECK(bits[1] == 0x3eaaa000);
    CHECK(bits[2] == 0x33800000);
}

TEST_CASE("what isn't SPIR-V is refused") {
    CHECK_FALSE(relax({1, 2, 3}).error.empty());
    CHECK_FALSE(relax({0x07230203, 0x00010300, 0, 4, 0, 0}).error.empty());
}
