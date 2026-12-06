#include "spirv_relax.h"

#include <cstddef>
#include <format>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace dream::shader_relax {
namespace {

// The SPIR-V opcodes and operands this needs, from the SPIR-V specification.
constexpr std::uint32_t k_magic = 0x07230203;
constexpr std::size_t k_header_words = 5;
constexpr std::uint32_t op_undef = 1;
constexpr std::uint32_t op_name = 5;
constexpr std::uint32_t op_member_name = 6;
constexpr std::uint32_t op_capability = 17;
constexpr std::uint32_t op_type_float = 22;
constexpr std::uint32_t op_type_vector = 23;
constexpr std::uint32_t op_type_matrix = 24;
constexpr std::uint32_t op_type_pointer = 32;
constexpr std::uint32_t op_type_function = 33;
constexpr std::uint32_t op_constant = 43;
constexpr std::uint32_t op_spec_constant = 50;
constexpr std::uint32_t op_function = 54;
constexpr std::uint32_t op_function_end = 56;
constexpr std::uint32_t op_variable = 59;
constexpr std::uint32_t op_decorate = 71;
constexpr std::uint32_t op_member_decorate = 72;
constexpr std::uint32_t op_copy_object = 83;
constexpr std::uint32_t op_f_convert = 115;
constexpr std::uint32_t capability_float16 = 9;
constexpr std::uint32_t decoration_relaxed_precision = 0;
constexpr std::uint32_t storage_private = 6;
constexpr std::uint32_t storage_function = 7;

bool is_type(std::uint32_t opcode) {
    return opcode >= 19 && opcode <= 39;
}
bool is_constant(std::uint32_t opcode) {
    return opcode >= 41 && opcode <= 52;
}
// Outside functions, only these have a result type and a result.
bool is_global_value(std::uint32_t opcode) {
    return opcode == op_undef || is_constant(opcode) || opcode == op_variable;
}
// Which of a type declaration's words name other types: the rest are literals, such as a vector's
// size, or ids of other kinds, such as an array's length.
bool names_type(std::uint32_t opcode, std::size_t word) {
    switch (opcode) {
    case 23: // OpTypeVector: component type, count
    case 24: // OpTypeMatrix: column type, count
    case 25: // OpTypeImage: sampled type, then literals
    case 27: // OpTypeSampledImage
    case 28: // OpTypeArray: element type, length
    case 29: // OpTypeRuntimeArray
        return word == 2;
    case 30: // OpTypeStruct: member types
    case 33: // OpTypeFunction: return and parameter types
        return word >= 2;
    case 32: // OpTypePointer: storage class, type
        return word == 3;
    default:
        return false;
    }
}

// Types that a module may declare only once for the same operands.
bool is_unique_type(std::uint32_t opcode) {
    return opcode == op_type_float || opcode == op_type_vector || opcode == op_type_matrix ||
           opcode == op_type_pointer || opcode == op_type_function;
}

// A half's bits as a float's, exactly: every half is a float.
std::uint32_t half_to_float_bits(std::uint32_t half) {
    const std::uint32_t sign = (half & 0x8000u) << 16;
    std::uint32_t exponent = (half >> 10) & 0x1fu;
    std::uint32_t mantissa = half & 0x3ffu;
    if (exponent == 0x1fu) {
        return sign | 0x7f800000u | (mantissa << 13);
    }
    if (exponent == 0) {
        if (mantissa == 0) {
            return sign;
        }
        // Subnormal: shifted up until its leading one is the implicit bit.
        exponent = 1;
        while ((mantissa & 0x400u) == 0) {
            mantissa <<= 1;
            --exponent;
        }
        mantissa &= 0x3ffu;
    }
    return sign | ((exponent + 112u) << 23) | (mantissa << 13);
}

struct Instruction {
    std::vector<std::uint32_t> words;
    std::uint32_t opcode = 0;
    // Inside a function's body, where every instruction with at least three words has its result
    // type first and its result second, except OpFunction itself; ids are never reused, so a word
    // in that place that names a type is one.
    bool in_function = false;

    bool has_result() const {
        return in_function ? words.size() >= 3 && opcode != op_function
                           : is_global_value(opcode) && words.size() >= 3;
    }
};

} // namespace

RelaxResult relax(const std::vector<std::uint32_t>& module) {
    RelaxResult result;
    if (module.size() < k_header_words || module[0] != k_magic) {
        result.error = "not a SPIR-V module";
        return result;
    }

    std::vector<Instruction> instructions;
    bool in_function = false;
    for (std::size_t at = k_header_words; at < module.size();) {
        const std::uint32_t count = module[at] >> 16;
        if (count == 0 || at + count > module.size()) {
            result.error = std::format("a broken instruction at word {}", at);
            return result;
        }
        Instruction instruction;
        instruction.words.assign(module.begin() + static_cast<std::ptrdiff_t>(at),
                                 module.begin() + static_cast<std::ptrdiff_t>(at + count));
        instruction.opcode = module[at] & 0xffffu;
        if (instruction.opcode == op_function) {
            in_function = true;
        }
        instruction.in_function = in_function;
        if (instruction.opcode == op_function_end) {
            in_function = false;
        }
        instructions.push_back(std::move(instruction));
        at += count;
    }

    // The 16-bit float type and the 32-bit one, if the module has them.
    std::uint32_t half_type = 0;
    std::uint32_t float_type = 0;
    for (const Instruction& instruction : instructions) {
        if (instruction.opcode != op_type_float) {
            continue;
        }
        if (instruction.words[2] == 16) {
            if (instruction.words.size() != 3) {
                result.error = "a 16-bit float with an encoding, such as bfloat16";
                return result;
            }
            half_type = instruction.words[1];
        } else if (instruction.words[2] == 32) {
            float_type = instruction.words[1];
        }
    }
    if (half_type == 0) {
        result.words = module;
        return result;
    }

    // Which types hold halves, through vectors, matrices, arrays, structs and pointers, which are
    // declared after what they are made of, and every value's type.
    std::unordered_set<std::uint32_t> holds_half{half_type};
    std::unordered_set<std::uint32_t> pointers;
    std::unordered_map<std::uint32_t, std::uint32_t> type_of;
    // Each type's opcode and operands, as declared: [opcode, operand...], keyed by the type.
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> declarations;
    for (const Instruction& instruction : instructions) {
        const std::vector<std::uint32_t>& words = instruction.words;
        // Instructions without a result, such as OpStore, have an id in that place, not a type.
        if (instruction.has_result() && declarations.contains(words[1])) {
            type_of[words[2]] = words[1];
        }
        if (is_type(instruction.opcode)) {
            std::vector<std::uint32_t> declaration{instruction.opcode};
            declaration.insert(declaration.end(), words.begin() + 2, words.end());
            declarations[words[1]] = std::move(declaration);
        }
        if (!is_type(instruction.opcode) || instruction.opcode == op_type_function) {
            continue;
        }
        const bool pointer = instruction.opcode == op_type_pointer;
        if (pointer) {
            pointers.insert(words[1]);
        }
        for (std::size_t word = 2; word < words.size(); ++word) {
            if (!names_type(instruction.opcode, word) || !holds_half.contains(words[word])) {
                continue;
            }
            holds_half.insert(words[1]);
            if (pointer && words[2] != storage_function && words[2] != storage_private) {
                result.error = "a 16-bit float in a shader's inputs, outputs or resources, whose "
                               "layout must not change";
                return result;
            }
            break;
        }
    }
    const auto is_half = [&](std::uint32_t type) { return holds_half.contains(type); };
    // Whether a scalar or vector type is made of 32-bit floats.
    const auto is_float32 = [&](std::uint32_t type) {
        auto found = declarations.find(type);
        if (found != declarations.end() && found->second[0] == op_type_vector) {
            found = declarations.find(found->second[1]);
        }
        return found != declarations.end() && found->second[0] == op_type_float &&
               found->second[1] == 32;
    };

    // The types: the half becomes the float, and those then the same as one before are dropped,
    // their uses taking that one.
    std::unordered_map<std::uint32_t, std::uint32_t> replaced;
    std::unordered_set<std::uint32_t> dropped;
    if (float_type != 0) {
        replaced[half_type] = float_type;
        dropped.insert(half_type);
    }
    const auto mapped = [&](std::uint32_t id) {
        const auto found = replaced.find(id);
        return found == replaced.end() ? id : found->second;
    };
    std::map<std::vector<std::uint32_t>, std::uint32_t> declared;
    for (Instruction& instruction : instructions) {
        if (!is_type(instruction.opcode)) {
            continue;
        }
        std::vector<std::uint32_t>& words = instruction.words;
        if (words[1] == half_type) {
            if (float_type != 0) {
                continue;
            }
            words[2] = 32;
        }
        for (std::size_t word = 2; word < words.size(); ++word) {
            if (names_type(instruction.opcode, word)) {
                words[word] = mapped(words[word]);
            }
        }
        if (!is_unique_type(instruction.opcode)) {
            continue;
        }
        std::vector<std::uint32_t> key(words.begin() + 2, words.end());
        key.insert(key.begin(), instruction.opcode);
        const auto [found, inserted] = declared.emplace(std::move(key), words[1]);
        if (!inserted) {
            replaced[words[1]] = found->second;
            dropped.insert(words[1]);
        }
    }

    std::vector<std::uint32_t> out(module.begin(),
                                   module.begin() + static_cast<std::ptrdiff_t>(k_header_words));
    out.reserve(module.size() + 64);
    std::vector<std::uint32_t> relaxed;
    std::size_t decorations_at = 0;
    for (Instruction& instruction : instructions) {
        std::vector<std::uint32_t>& words = instruction.words;
        const std::uint32_t opcode = instruction.opcode;
        if (opcode == op_capability && words[1] == capability_float16) {
            continue;
        }
        if (is_type(opcode) && dropped.contains(words[1])) {
            continue;
        }
        // Names and decorations go with their dropped types.
        if ((opcode == op_name || opcode == op_member_name || opcode == op_decorate ||
             opcode == op_member_decorate) &&
            dropped.contains(words[1])) {
            continue;
        }
        if (decorations_at == 0 && !instruction.in_function &&
            (is_type(opcode) || is_global_value(opcode))) {
            decorations_at = out.size();
        }

        if (instruction.has_result()) {
            const std::uint32_t type = words[1];
            if (opcode == op_spec_constant && type == half_type) {
                result.error = "a 16-bit specialization constant";
                return result;
            }
            if (opcode == op_constant && type == half_type) {
                words[3] = half_to_float_bits(words[3] & 0xffffu);
            }
            if (opcode == op_f_convert) {
                // Between a half and a float, which are now both floats: a copy.
                const auto operand = type_of.find(words[3]);
                const bool from_half = operand != type_of.end() && is_half(operand->second);
                if (from_half != is_half(type)) {
                    if (operand == type_of.end() ||
                        !is_float32(from_half ? type : operand->second)) {
                        result.error = "a conversion between a 16-bit float and a type other than "
                                       "a 32-bit float";
                        return result;
                    }
                    words[0] = (words[0] & 0xffff0000u) | op_copy_object;
                    // A copy of a lower-precision value is one too. Left unmarked, the copy
                    // crashed NVIDIA's Vulkan shader compiler.
                    if (from_half && !is_half(type)) {
                        relaxed.push_back(words[2]);
                    }
                }
            }
            // Values computed at lower precision, and variables that hold them; not constants,
            // which are exact, nor pointers into variables.
            if (is_half(type) && !is_constant(opcode) &&
                (!pointers.contains(type) || opcode == op_variable)) {
                relaxed.push_back(words[2]);
            }
            words[1] = mapped(type);
        }
        if (opcode == op_function) {
            words[1] = mapped(words[1]);
            words[4] = mapped(words[4]);
        }
        out.insert(out.end(), words.begin(), words.end());
    }

    // Annotations come before the first type, constant or global variable.
    std::vector<std::uint32_t> decorations;
    for (const std::uint32_t id : relaxed) {
        decorations.insert(decorations.end(),
                           {(3u << 16) | op_decorate, id, decoration_relaxed_precision});
    }
    if (decorations_at == 0) {
        decorations_at = out.size();
    }
    out.insert(out.begin() + static_cast<std::ptrdiff_t>(decorations_at), decorations.begin(),
               decorations.end());
    result.words = std::move(out);
    result.relaxed = static_cast<std::uint32_t>(relaxed.size());
    return result;
}

} // namespace dream::shader_relax
