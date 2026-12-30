// Rewrites a compiled SPIR-V shader's 16-bit floats as 32-bit ones marked RelaxedPrecision, at build
// time, after slangc (ADR 0078):
//
//     dream_shader_relax <in.spv> <out.spv>
//
// The two paths may be the same file. A shader without halves is written unchanged.

#include "spirv_relax.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: dream_shader_relax <in.spv> <out.spv>\n");
        return 2;
    }
    std::vector<char> bytes;
    {
        std::ifstream in(argv[1], std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "dream_shader_relax: can't read %s\n", argv[1]);
            return 1;
        }
        bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (bytes.size() % 4 != 0) {
        std::fprintf(stderr, "dream_shader_relax: %s is not a SPIR-V module\n", argv[1]);
        return 1;
    }
    std::vector<std::uint32_t> words(bytes.size() / 4);
    for (std::size_t i = 0; i < words.size(); ++i) {
        words[i] = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i * 4])) |
                   static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i * 4 + 1])) << 8 |
                   static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i * 4 + 2])) << 16 |
                   static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i * 4 + 3])) << 24;
    }

    const dream::shader_relax::RelaxResult result = dream::shader_relax::relax(words);
    if (!result.error.empty()) {
        std::fprintf(stderr, "dream_shader_relax: %s has %s\n", argv[1], result.error.c_str());
        return 1;
    }

    std::ofstream out(argv[2], std::ios::binary | std::ios::trunc);
    for (const std::uint32_t word : result.words) {
        const char little[4] = {static_cast<char>(word & 0xff), static_cast<char>(word >> 8 & 0xff),
                                static_cast<char>(word >> 16 & 0xff),
                                static_cast<char>(word >> 24 & 0xff)};
        out.write(little, 4);
    }
    out.close();
    if (!out) {
        std::fprintf(stderr, "dream_shader_relax: can't write %s\n", argv[2]);
        return 1;
    }
    return 0;
}
