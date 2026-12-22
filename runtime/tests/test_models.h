#pragma once

// Small .glb files written by hand, for the tests that read models.

#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime::tests {

inline void append_u32(std::vector<std::byte>& out, std::uint32_t value) {
    const auto* const bytes = reinterpret_cast<const std::byte*>(&value);
    out.insert(out.end(), bytes, bytes + 4);
}

// Packs JSON and binary data into a .glb file.
inline std::vector<std::byte> make_glb(std::string json, const std::vector<std::byte>& binary) {
    while (json.size() % 4 != 0) {
        json.push_back(' ');
    }
    std::vector<std::byte> padded = binary;
    while (padded.size() % 4 != 0) {
        padded.push_back(std::byte{0});
    }

    std::vector<std::byte> file;
    append_u32(file, 0x46546C67);
    append_u32(file, 2);
    append_u32(file, static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + padded.size()));
    append_u32(file, static_cast<std::uint32_t>(json.size()));
    append_u32(file, 0x4E4F534A);
    const auto text = std::as_bytes(std::span(json));
    file.insert(file.end(), text.begin(), text.end());
    append_u32(file, static_cast<std::uint32_t>(padded.size()));
    append_u32(file, 0x004E4942);
    file.insert(file.end(), padded.begin(), padded.end());
    return file;
}

template <typename T> void append(std::vector<std::byte>& out, std::span<const T> values) {
    const auto bytes = std::as_bytes(values);
    out.insert(out.end(), bytes.begin(), bytes.end());
}

// One triangle in the XY plane, facing +Z.
inline constexpr float k_positions[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
inline constexpr float k_normals[] = {0, 0, 1, 0, 0, 1, 0, 0, 1};
inline constexpr float k_uvs[] = {0, 0, 1, 0, 0, 1};
inline constexpr std::uint16_t k_indices[] = {0, 1, 2};

inline std::vector<std::byte> triangle_binary() {
    std::vector<std::byte> binary;
    append<float>(binary, k_positions);
    append<float>(binary, k_normals);
    append<float>(binary, k_uvs);
    append<std::uint16_t>(binary, k_indices);
    return binary;
}

inline constexpr const char* k_views = R"("bufferViews":[
{"buffer":0,"byteOffset":0,"byteLength":36},
{"buffer":0,"byteOffset":36,"byteLength":36},
{"buffer":0,"byteOffset":72,"byteLength":24},
{"buffer":0,"byteOffset":96,"byteLength":6}])";

inline constexpr const char* k_accessors = R"("accessors":[
{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},
{"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"},
{"bufferView":3,"componentType":5123,"count":3,"type":"SCALAR"}])";

inline std::string model_json(const std::string& node, const std::string& attributes,
                              const std::string& extra = {}) {
    return std::format(
        R"({{"asset":{{"version":"2.0"}},"scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{}],
"meshes":[{{"primitives":[{{"attributes":{},"indices":3,"material":0}}]}}],
"materials":[{{"pbrMetallicRoughness":{{"baseColorFactor":[0.5,0.25,0.75,1]}}}}],
"buffers":[{{"byteLength":104}}],{},{}{}}})",
        node, attributes, k_views, k_accessors, extra);
}

inline constexpr const char* k_attributes = R"({"POSITION":0,"NORMAL":1,"TEXCOORD_0":2})";

} // namespace dream::runtime::tests
