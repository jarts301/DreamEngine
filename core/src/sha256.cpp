#include "dream/core/sha256.h"

#include <algorithm>
#include <cstring>

namespace dream::core {
namespace {

constexpr std::array<std::uint32_t, 64> k_rounds{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

constexpr std::uint32_t rotate(std::uint32_t value, int by) {
    return (value >> by) | (value << (32 - by));
}

class Hasher {
public:
    void add(const std::uint8_t* data, std::size_t size) {
        m_length += size;
        while (size > 0) {
            const std::size_t taken = std::min(size, m_block.size() - m_filled);
            std::memcpy(m_block.data() + m_filled, data, taken);
            m_filled += taken;
            data += taken;
            size -= taken;
            if (m_filled == m_block.size()) {
                compress();
                m_filled = 0;
            }
        }
    }

    Sha256Digest finish() {
        const std::uint64_t bits = m_length * 8;
        const std::uint8_t one = 0x80;
        add(&one, 1);
        const std::uint8_t zero = 0;
        while (m_filled != 56) {
            add(&zero, 1);
        }
        std::array<std::uint8_t, 8> length{};
        for (int i = 0; i < 8; ++i) {
            length[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
        }
        add(length.data(), length.size());
        Sha256Digest digest{};
        for (std::size_t i = 0; i < 8; ++i) {
            for (std::size_t j = 0; j < 4; ++j) {
                digest[i * 4 + j] = static_cast<std::uint8_t>(m_state[i] >> (24 - 8 * j));
            }
        }
        return digest;
    }

private:
    void compress() {
        std::array<std::uint32_t, 64> words{};
        for (std::size_t i = 0; i < 16; ++i) {
            words[i] = static_cast<std::uint32_t>(m_block[i * 4]) << 24 |
                       static_cast<std::uint32_t>(m_block[i * 4 + 1]) << 16 |
                       static_cast<std::uint32_t>(m_block[i * 4 + 2]) << 8 |
                       static_cast<std::uint32_t>(m_block[i * 4 + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 =
                rotate(words[i - 15], 7) ^ rotate(words[i - 15], 18) ^ (words[i - 15] >> 3);
            const std::uint32_t s1 =
                rotate(words[i - 2], 17) ^ rotate(words[i - 2], 19) ^ (words[i - 2] >> 10);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }
        std::array<std::uint32_t, 8> v = m_state;
        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotate(v[4], 6) ^ rotate(v[4], 11) ^ rotate(v[4], 25);
            const std::uint32_t choose = (v[4] & v[5]) ^ (~v[4] & v[6]);
            const std::uint32_t first = v[7] + s1 + choose + k_rounds[i] + words[i];
            const std::uint32_t s0 = rotate(v[0], 2) ^ rotate(v[0], 13) ^ rotate(v[0], 22);
            const std::uint32_t majority = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
            const std::uint32_t second = s0 + majority;
            v = {first + second, v[0], v[1], v[2], v[3] + first, v[4], v[5], v[6]};
        }
        for (std::size_t i = 0; i < 8; ++i) {
            m_state[i] += v[i];
        }
    }

    std::array<std::uint32_t, 8> m_state{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<std::uint8_t, 64> m_block{};
    std::size_t m_filled = 0;
    std::uint64_t m_length = 0;
};

const std::uint8_t* bytes_of(std::string_view text) {
    return reinterpret_cast<const std::uint8_t*>(text.data());
}

} // namespace

Sha256Digest sha256(std::span<const std::byte> data) {
    Hasher hasher;
    hasher.add(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    return hasher.finish();
}

Sha256Digest sha256(std::string_view text) {
    Hasher hasher;
    hasher.add(bytes_of(text), text.size());
    return hasher.finish();
}

Sha256Digest hmac_sha256(std::string_view key, std::string_view message) {
    std::array<std::uint8_t, 64> block{};
    if (key.size() > block.size()) {
        const Sha256Digest short_key = sha256(key);
        std::memcpy(block.data(), short_key.data(), short_key.size());
    } else if (!key.empty()) {
        std::memcpy(block.data(), key.data(), key.size());
    }
    std::array<std::uint8_t, 64> inner_pad{};
    std::array<std::uint8_t, 64> outer_pad{};
    for (std::size_t i = 0; i < block.size(); ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(block[i] ^ 0x36);
        outer_pad[i] = static_cast<std::uint8_t>(block[i] ^ 0x5c);
    }
    Hasher inner;
    inner.add(inner_pad.data(), inner_pad.size());
    inner.add(bytes_of(message), message.size());
    const Sha256Digest inner_digest = inner.finish();
    Hasher outer;
    outer.add(outer_pad.data(), outer_pad.size());
    outer.add(inner_digest.data(), inner_digest.size());
    return outer.finish();
}

std::string hex(const Sha256Digest& digest) {
    static constexpr char k_digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(digest.size() * 2);
    for (const std::uint8_t byte : digest) {
        text.push_back(k_digits[byte >> 4]);
        text.push_back(k_digits[byte & 0x0f]);
    }
    return text;
}

bool same_in_constant_time(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        difference |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return difference == 0;
}

} // namespace dream::core
