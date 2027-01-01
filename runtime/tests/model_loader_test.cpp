#include "dream/runtime/model.h"

#include "fake_device.h"
#include "test_models.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using doctest::Approx;
using dream::runtime::tests::FakeDevice;
using dream::runtime::tests::FakeDeviceState;
using namespace dream::runtime::tests;

namespace {

// A real two-pixel PNG: one red pixel, then one blue pixel.
constexpr unsigned char k_png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48,
    0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00,
    0x00, 0x7b, 0x40, 0xe8, 0xdd, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78,
    0xda, 0x63, 0xf8, 0xcf, 0x00, 0x04, 0xff, 0x01, 0x07, 0x00, 0x01, 0xff, 0x3d, 0x7d,
    0x8c, 0x49, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

std::span<const std::byte> png_file() {
    return std::as_bytes(std::span(k_png));
}

} // namespace

TEST_CASE("decode_image reads a PNG from the top row down") {
    const core::Result<ImageData> image = decode_image(png_file());
    REQUIRE(image.has_value());

    CHECK(image.value().width == 2);
    CHECK(image.value().height == 1);
    REQUIRE(image.value().pixels.size() == 8);
    CHECK(image.value().pixels[0] == std::byte{255});
    CHECK(image.value().pixels[2] == std::byte{0});
    CHECK(image.value().pixels[3] == std::byte{255});
    CHECK(image.value().pixels[4] == std::byte{0});
    CHECK(image.value().pixels[6] == std::byte{255});
}

TEST_CASE("decode_image reads a PNG whose first data chunk is empty") {
    constexpr std::ptrdiff_t k_first_data_chunk = 33;
    constexpr unsigned char k_empty_chunk[] = {0x00, 0x00, 0x00, 0x00, 0x49, 0x44,
                                               0x41, 0x54, 0x35, 0xaf, 0x06, 0x1e};
    const auto empty = std::as_bytes(std::span(k_empty_chunk));
    std::vector<std::byte> file(png_file().begin(), png_file().end());
    file.insert(file.begin() + k_first_data_chunk, empty.begin(), empty.end());

    const core::Result<ImageData> image = decode_image(file);
    REQUIRE(image.has_value());
    CHECK(image.value().pixels == decode_image(png_file()).value().pixels);
}

TEST_CASE("decode_image rejects files that aren't images") {
    const std::array<std::byte, 4> junk{};
    CHECK_FALSE(decode_image(junk).has_value());
    CHECK_FALSE(decode_image({}).has_value());
}

// Found by fuzz/image_fuzzer.cpp (ADR 0142).
TEST_CASE("decode_image refuses small files that would take gigabytes") {
    // A PNG's and a JPEG's headers, then nothing. Their widths and heights are put in below.
    std::vector<std::byte> png(png_file().begin(), png_file().end());
    constexpr unsigned char k_jpeg[] = {0xff, 0xd8, 0xff, 0xc0, 0x00, 0x0b, 0x08, 0x00,
                                        0x00, 0x00, 0x00, 0x01, 0x01, 0x11, 0x00};
    const auto start = std::as_bytes(std::span(k_jpeg));
    std::vector<std::byte> jpeg(start.begin(), start.end());
    const auto message = [](const std::vector<std::byte>& file) {
        const core::Result<ImageData> image = decode_image(file);
        REQUIRE_FALSE(image.has_value());
        return image.error().message;
    };

    png[18] = png[22] = std::byte{0x40}; // 16384 or a little more, each way.
    CHECK(message(png).find("512 MB") != std::string::npos);
    png.assign(png_file().begin(), png_file().end());
    png[33] = std::byte{0x40}; // The length of its data, over 1 GB.
    CHECK(message(png).find("cut short") != std::string::npos);
    jpeg[7] = jpeg[9] = std::byte{0x40};
    CHECK(message(jpeg).find("512 MB") != std::string::npos);
    jpeg[7] = jpeg[9] = std::byte{0x20};
    CHECK(message(jpeg).find("cut short") != std::string::npos);
    jpeg.insert(jpeg.begin(), std::byte{0xff}); // stb_image passes over more of these.
    CHECK(message(jpeg).find("cut short") != std::string::npos);

    jpeg[8] = jpeg[10] = std::byte{0};
    jpeg[9] = jpeg[11] = std::byte{0x08};
    for (int scan = 0; scan < 1000; ++scan) {
        jpeg.insert(jpeg.end(), {std::byte{0xff}, std::byte{0xda}});
    }
    CHECK(message(jpeg).find("too many scans") != std::string::npos);
}

TEST_CASE("parse_glb reads geometry and material") {
    const auto file = make_glb(model_json(R"({"mesh":0})", k_attributes), triangle_binary());

    const core::Result<ModelData> model = parse_glb(file);
    REQUIRE(model.has_value());

    REQUIRE(model.value().vertices.size() == 3);
    CHECK(model.value().vertices[1].position.x == Approx(1.0f));
    CHECK(model.value().vertices[2].normal.z == Approx(1.0f));
    CHECK(model.value().vertices[2].uv.y == Approx(1.0f));
    CHECK(model.value().indices == std::vector<std::uint32_t>{0, 1, 2});

    REQUIRE(model.value().parts.size() == 1);
    CHECK(model.value().parts[0].index_count == 3);

    REQUIRE(model.value().materials.size() == 1);
    CHECK(model.value().materials[0].base_color.y == Approx(0.25f));
    CHECK(model.value().materials[0].image == -1);
}

TEST_CASE("parse_glb reads numbers that start anywhere in the file") {
    // C++ allows reading a number in place only at some addresses, which the sanitizers check.
    for (const bool wide : {false, true}) {
        std::vector<std::byte> binary{std::byte{0}};
        append<float>(binary, k_positions);
        append<float>(binary, k_normals);
        append<float>(binary, k_uvs);
        if (wide) {
            constexpr std::uint32_t k_wide_indices[] = {0, 1, 2};
            append<std::uint32_t>(binary, k_wide_indices);
        } else {
            append<std::uint16_t>(binary, k_indices);
        }
        const std::string json = std::format(
            R"({{"asset":{{"version":"2.0"}},"scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{{"mesh":0}}],
"meshes":[{{"primitives":[{{"attributes":{},"indices":3}}]}}],"buffers":[{{"byteLength":{}}}],
"bufferViews":[{{"buffer":0,"byteOffset":1,"byteLength":36}},
{{"buffer":0,"byteOffset":37,"byteLength":36}},{{"buffer":0,"byteOffset":73,"byteLength":24}},
{{"buffer":0,"byteOffset":97,"byteLength":{}}}],"accessors":[
{{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}},
{{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"}},
{{"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"}},
{{"bufferView":3,"componentType":{},"count":3,"type":"SCALAR"}}]}})",
            k_attributes, binary.size(), wide ? 12 : 6, wide ? 5125 : 5123);
        const auto model = parse_glb(make_glb(json, binary));
        REQUIRE(model.has_value());
        REQUIRE(model.value().vertices.size() == 3);
        CHECK(model.value().vertices[1].position.x == doctest::Approx(1.0f));
        CHECK(model.value().indices == std::vector<std::uint32_t>{0, 1, 2});
    }
}

TEST_CASE("parse_glb bakes a node's transform into the vertices") {
    const auto file = make_glb(
        model_json(R"({"mesh":0,"translation":[10,0,0],"scale":[2,1,1]})", k_attributes),
        triangle_binary());

    const core::Result<ModelData> model = parse_glb(file);
    REQUIRE(model.has_value());

    CHECK(model.value().vertices[0].position.x == Approx(10.0f));
    CHECK(model.value().vertices[1].position.x == Approx(12.0f));
    CHECK(model.value().vertices[0].normal.z == Approx(1.0f));
}

TEST_CASE("parse_glb allows a missing texture coordinate set") {
    const auto file =
        make_glb(model_json(R"({"mesh":0})", R"({"POSITION":0,"NORMAL":1})"), triangle_binary());

    const core::Result<ModelData> model = parse_glb(file);
    REQUIRE(model.has_value());
    CHECK(model.value().vertices[1].uv.x == Approx(0.0f));
}

TEST_CASE("parse_glb asks for normals when they are missing") {
    const auto file =
        make_glb(model_json(R"({"mesh":0})", R"({"POSITION":0})"), triangle_binary());

    const core::Result<ModelData> model = parse_glb(file);
    REQUIRE_FALSE(model.has_value());
    CHECK(model.error().message.find("normals") != std::string::npos);
}

TEST_CASE("parse_glb rejects something that isn't a model") {
    const std::array<std::byte, 32> junk{};
    CHECK_FALSE(parse_glb(junk).has_value());
    CHECK_FALSE(parse_glb({}).has_value());
}

TEST_CASE("parse_glb rejects a file with no meshes") {
    const auto file = make_glb(R"({"asset":{"version":"2.0"}})", {});

    const core::Result<ModelData> model = parse_glb(file);
    REQUIRE_FALSE(model.has_value());
    CHECK(model.error().message.find("no meshes") != std::string::npos);
}

TEST_CASE("create_model_asset creates one texture per image and links materials to them") {
    ModelData data;
    data.vertices.resize(3);
    data.indices = {0, 1, 2};
    data.images.push_back(
        ImageData{.width = 2, .height = 1, .pixels = std::vector<std::byte>(8), .name = "colors"});
    data.images.push_back(ImageData{.width = 2,
                                    .height = 1,
                                    .pixels = std::vector<std::byte>(8),
                                    .color = false,
                                    .name = "normals"});
    data.materials.push_back(ModelMaterialData{.metallic = 0.25f,
                                               .roughness = 0.75f,
                                               .emissive = core::Vec3{2.0f, 0.0f, 0.0f},
                                               .image = 0,
                                               .normal_image = 1,
                                               .metallic_roughness_image = 1,
                                               .occlusion_image = 1,
                                               .emissive_image = 0});
    data.materials.push_back(ModelMaterialData{.base_color = core::Vec4{1, 0, 0, 1}});
    data.parts.push_back(ModelPart{.first_index = 0, .index_count = 3, .material = 1, .bounds = {}});

    FakeDeviceState state;
    FakeDevice device(state);

    const core::Result<ModelAsset> asset = create_model_asset(device, data);
    REQUIRE(asset.has_value());

    CHECK(state.calls == std::vector<std::string>{"texture 2x1", "texture 2x1"});
    // Colors are read as sRGB, and data such as normal maps as they are.
    REQUIRE(state.textures.size() == 2);
    CHECK(state.textures[0].format == rhi::TextureFormat::Rgba8Srgb);
    CHECK(state.textures[1].format == rhi::TextureFormat::Rgba8Unorm);

    REQUIRE(asset.value().materials.size() == 2);
    const ModelMaterial& textured = asset.value().materials[0];
    CHECK(textured.base_color_texture.is_valid());
    CHECK(textured.emissive_texture == textured.base_color_texture);
    CHECK(textured.normal_texture.is_valid());
    CHECK(textured.normal_texture != textured.base_color_texture);
    CHECK(textured.metallic_roughness_texture == textured.normal_texture);
    CHECK(textured.occlusion_texture == textured.normal_texture);
    CHECK(textured.metallic == 0.25f);
    CHECK(textured.roughness == 0.75f);
    CHECK(textured.emissive.x == 2.0f);
    CHECK_FALSE(asset.value().materials[1].base_color_texture.is_valid());
    CHECK_FALSE(asset.value().materials[1].normal_texture.is_valid());
}

namespace {

// The triangle with a texture whose images are in files of their own, `images` as glTF JSON. The
// texture's own JSON is `texture`.
std::vector<std::byte> textured_glb(const std::string& texture, const std::string& images) {
    std::string json = model_json(R"({"mesh":0})", k_attributes,
                                  std::format(R"(,"textures":[{}],"images":{})", texture, images));
    const std::string plain = R"("pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,0.75,1]})";
    const std::string textured =
        R"("pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,0.75,1],)"
        R"("baseColorTexture":{"index":0}})";
    json.replace(json.find(plain), plain.size(), textured);
    return make_glb(json, triangle_binary());
}

// A file that starts like a KTX2 texture, enough for parse_glb, which only keeps it.
std::vector<std::byte> ktx2_lookalike() {
    constexpr unsigned char k_identifier[] = {0xAB, 'K',  'T',  'X',  ' ',  '2',
                                              '0',  0xBB, '\r', '\n', 0x1A, '\n'};
    const auto bytes = std::as_bytes(std::span(k_identifier));
    return {bytes.begin(), bytes.end()};
}

} // namespace

TEST_CASE("parse_glb reads an image from a file beside the model") {
    const std::vector<std::byte> file =
        textured_glb(R"({"source":0})", R"([{"uri":"textures/two%20pixels.png"}])");
    std::vector<std::string> asked;
    const ModelFileReader read = [&](std::string_view path) -> core::Result<std::vector<std::byte>> {
        asked.emplace_back(path);
        return std::vector<std::byte>(png_file().begin(), png_file().end());
    };

    const core::Result<ModelData> model = parse_glb(file, read);
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    // The URI is decoded.
    CHECK(asked == std::vector<std::string>{"textures/two pixels.png"});
    REQUIRE(model.value().images.size() == 1);
    CHECK(model.value().images[0].width == 2);
    CHECK(model.value().images[0].ktx2.empty());
    CHECK(model.value().images[0].file == "textures/two pixels.png");
    CHECK(model.value().materials[0].image == 0);

    SUBCASE("which needs a reader") {
        CHECK_FALSE(parse_glb(file).has_value());
    }
    SUBCASE("and reports a file that can't be read") {
        const ModelFileReader missing = [](std::string_view) -> core::Result<std::vector<std::byte>> {
            return core::Error{core::ErrorCode::NotFound, "no such file"};
        };
        const core::Result<ModelData> failed = parse_glb(file, missing);
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().message.find("textures/two pixels.png") != std::string::npos);
    }
}

TEST_CASE("parse_glb reads every texture and factor of a metallic-roughness material") {
    std::string json = model_json(
        R"({"mesh":0})", k_attributes,
        R"(,"textures":[{"source":0},{"source":1}],"images":[{"uri":"color.png"},{"uri":"data.png"}],)"
        R"("extensionsUsed":["KHR_materials_emissive_strength"])");
    const std::string plain =
        R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,0.75,1]}}])";
    const std::string full =
        R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,0.75,1],)"
        R"("baseColorTexture":{"index":0},"metallicFactor":0.25,"roughnessFactor":0.5,)"
        R"("metallicRoughnessTexture":{"index":1}},)"
        R"("normalTexture":{"index":1,"scale":0.5},"occlusionTexture":{"index":1,"strength":0.75},)"
        R"("emissiveTexture":{"index":0},"emissiveFactor":[1,0.5,0],)"
        R"("extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":4}}}])";
    json.replace(json.find(plain), plain.size(), full);
    const ModelFileReader read = [](std::string_view) -> core::Result<std::vector<std::byte>> {
        return std::vector<std::byte>(png_file().begin(), png_file().end());
    };

    const core::Result<ModelData> model = parse_glb(make_glb(json, triangle_binary()), read);
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    const ModelData& data = model.value();
    REQUIRE(data.materials.size() == 1);
    const ModelMaterialData& material = data.materials[0];
    CHECK(material.metallic == Approx(0.25f));
    CHECK(material.roughness == Approx(0.5f));
    CHECK(material.normal_scale == Approx(0.5f));
    CHECK(material.occlusion_strength == Approx(0.75f));
    CHECK(material.emissive.x == Approx(4.0f));
    CHECK(material.emissive.y == Approx(2.0f));

    // One image for the colors, and one for the data, each decoded once.
    REQUIRE(data.images.size() == 2);
    CHECK(material.image == material.emissive_image);
    CHECK(data.images[static_cast<std::size_t>(material.image)].color);
    CHECK(data.images[static_cast<std::size_t>(material.image)].name == "color.png");
    CHECK(material.normal_image == material.metallic_roughness_image);
    CHECK(material.normal_image == material.occlusion_image);
    CHECK_FALSE(data.images[static_cast<std::size_t>(material.normal_image)].color);
}

TEST_CASE("parse_glb keeps an image read both as colors and as data twice") {
    std::string json = model_json(R"({"mesh":0})", k_attributes,
                                  R"(,"textures":[{"source":0}],"images":[{"uri":"both.png"}])");
    const std::string plain = R"("pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,0.75,1]})";
    json.replace(json.find(plain), plain.size(),
                 R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0}},)"
                 R"("normalTexture":{"index":0})");
    const ModelFileReader read = [](std::string_view) -> core::Result<std::vector<std::byte>> {
        return std::vector<std::byte>(png_file().begin(), png_file().end());
    };
    const core::Result<ModelData> model = parse_glb(make_glb(json, triangle_binary()), read);
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    REQUIRE(model.value().images.size() == 2);
    CHECK(model.value().images[0].color != model.value().images[1].color);
}

TEST_CASE("parse_glb reads alpha modes, cutoffs and double-sidedness") {
    const auto material_with = [](const std::string& extra) {
        std::string json = model_json(R"({"mesh":0})", k_attributes);
        const std::string plain =
            R"("pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,0.75,1]})";
        json.replace(json.find(plain), plain.size(), plain + extra);
        const core::Result<ModelData> model = parse_glb(make_glb(json, triangle_binary()));
        REQUIRE_MESSAGE(model.has_value(), model.error().message);
        return model.value().materials[0];
    };

    const ModelMaterialData opaque = material_with("");
    CHECK(opaque.alpha_mode == renderer::AlphaMode::Opaque);
    CHECK_FALSE(opaque.double_sided);

    const ModelMaterialData mask = material_with(R"(,"alphaMode":"MASK")");
    CHECK(mask.alpha_mode == renderer::AlphaMode::Mask);
    CHECK(mask.alpha_cutoff == Approx(0.5f));

    const ModelMaterialData leaf =
        material_with(R"(,"alphaMode":"MASK","alphaCutoff":0.3,"doubleSided":true)");
    CHECK(leaf.alpha_cutoff == Approx(0.3f));
    CHECK(leaf.double_sided);

    const ModelMaterialData glass = material_with(R"(,"alphaMode":"BLEND")");
    CHECK(glass.alpha_mode == renderer::AlphaMode::Blend);
}

TEST_CASE("parse_glb follows glTF's defaults: metallic and rough") {
    std::string json = model_json(R"({"mesh":0})", k_attributes);
    const std::string plain = R"("pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,0.75,1]})";
    json.replace(json.find(plain), plain.size(), R"("name":"plain")");
    const core::Result<ModelData> model = parse_glb(make_glb(json, triangle_binary()));
    REQUIRE(model.has_value());
    CHECK(model.value().materials[0].metallic == 1.0f);
    CHECK(model.value().materials[0].roughness == 1.0f);
    CHECK(model.value().materials[0].normal_image == -1);
    CHECK(model.value().materials[0].emissive.x == 0.0f);
}

TEST_CASE("parse_glb reads tangents, turning them with the node") {
    // The triangle, then a tangent per vertex along +X with its bitangent along +Y.
    std::vector<std::byte> binary = triangle_binary();
    while (binary.size() % 4 != 0) {
        binary.push_back(std::byte{0});
    }
    constexpr float k_tangents[] = {1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1};
    append<float>(binary, k_tangents);
    const auto json_for = [](const std::string& node) {
        std::string json = model_json(node, R"({"POSITION":0,"NORMAL":1,"TEXCOORD_0":2,"TANGENT":4})");
        json.replace(json.find(R"("byteLength":104)"), 16, R"("byteLength":152)");
        json.replace(json.find(R"("byteLength":6}])"), 16,
                     R"("byteLength":6},{"buffer":0,"byteOffset":104,"byteLength":48}])");
        json.replace(json.find(R"("type":"SCALAR"}])"), 17,
                     R"("type":"SCALAR"},{"bufferView":4,"componentType":5126,"count":3,"type":"VEC4"}])");
        return json;
    };

    const core::Result<ModelData> plain = parse_glb(make_glb(json_for(R"({"mesh":0})"), binary));
    REQUIRE_MESSAGE(plain.has_value(), plain.error().message);
    CHECK(plain.value().vertices[0].tangent.x == Approx(1.0f));
    CHECK(plain.value().vertices[0].tangent.w == 1.0f);

    // Mirrored across X: the tangent turns around, and so does the bitangent's sign.
    const core::Result<ModelData> mirrored =
        parse_glb(make_glb(json_for(R"({"mesh":0,"scale":[-1,1,1]})"), binary));
    REQUIRE_MESSAGE(mirrored.has_value(), mirrored.error().message);
    CHECK(mirrored.value().vertices[0].tangent.x == Approx(-1.0f));
    CHECK(mirrored.value().vertices[0].tangent.w == -1.0f);
}

TEST_CASE("parse_glb keeps a KTX2 image, preferring KHR_texture_basisu's") {
    const std::vector<std::byte> file = textured_glb(
        R"({"source":0,"extensions":{"KHR_texture_basisu":{"source":1}}})",
        R"([{"uri":"plain.png"},{"uri":"cooked.ktx2"}])");
    std::vector<std::string> asked;
    const ModelFileReader read = [&](std::string_view path) -> core::Result<std::vector<std::byte>> {
        asked.emplace_back(path);
        return ktx2_lookalike();
    };

    const core::Result<ModelData> model = parse_glb(file, read);
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    CHECK(asked == std::vector<std::string>{"cooked.ktx2"});
    REQUIRE(model.value().images.size() == 1);
    CHECK(model.value().images[0].ktx2 == ktx2_lookalike());
    CHECK(model.value().images[0].pixels.empty());
}

namespace {

// Keeps the first `keep` fraction of the triangles it is given, and says how far they stray.
class HalvingSimplifier final : public mesh_simplifier::MeshSimplifier {
public:
    core::Result<mesh_simplifier::Simplified> simplify(
        const mesh_simplifier::Request& request) override {
        ++calls;
        CHECK(request.stride == sizeof(ModelVertex));
        CHECK(request.keep_borders);
        const std::size_t count = request.target_index_count / 3 * 3;
        mesh_simplifier::Simplified result;
        result.indices.assign(request.indices.begin(),
                              request.indices.begin() + static_cast<std::ptrdiff_t>(count));
        result.error = 1.0f / static_cast<float>(count + 1);
        return result;
    }
    int calls = 0;
};

ModelData triangles(std::uint32_t count) {
    ModelData data;
    data.vertices.resize(3);
    for (std::uint32_t triangle = 0; triangle < count; ++triangle) {
        data.indices.insert(data.indices.end(), {0, 1, 2});
    }
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = count * 3, .material = 0, .bounds = {}});
    return data;
}

} // namespace

TEST_CASE("generate_lods appends simpler versions of each part after its indices") {
    ModelData data = triangles(400);
    HalvingSimplifier simplifier;
    REQUIRE(generate_lods(data, simplifier).has_value());

    const ModelPart& part = data.parts[0];
    REQUIRE(part.lods.size() == 3);
    // Half, a quarter and an eighth of the triangles, each after the last.
    CHECK(part.lods[0].first_index == 1200);
    CHECK(part.lods[0].index_count == 600);
    CHECK(part.lods[1].first_index == 1800);
    CHECK(part.lods[1].index_count == 300);
    CHECK(part.lods[2].index_count == 150);
    CHECK(data.indices.size() == 1200 + 600 + 300 + 150);
    // Each version strays further than the last.
    CHECK(part.lods[0].error < part.lods[1].error);
    CHECK(part.lods[1].error < part.lods[2].error);
}

TEST_CASE("generate_lods leaves small parts alone and stops when a version saves too little") {
    HalvingSimplifier simplifier;
    ModelData small = triangles(20);
    REQUIRE(generate_lods(small, simplifier).has_value());
    CHECK(small.parts[0].lods.empty());
    CHECK(simplifier.calls == 0);

    // Aiming for nine tenths saves too little to be worth a version.
    ModelData data = triangles(400);
    REQUIRE(generate_lods(data, simplifier, LodOptions{.reduction = 0.9f}).has_value());
    CHECK(data.parts[0].lods.empty());
    CHECK(data.indices.size() == 1200);
}

namespace {

// Gives each corner the tangent its test asks for.
class ListedTangents final : public tangent_generator::TangentGenerator {
public:
    explicit ListedTangents(std::vector<core::Vec4> tangents) : m_tangents(std::move(tangents)) {}

    core::Result<std::vector<core::Vec4>> generate(
        const tangent_generator::Request& request) override {
        ++calls;
        CHECK(request.stride == sizeof(ModelVertex));
        CHECK(request.uv_offset == offsetof(ModelVertex, uv));
        return std::vector<core::Vec4>(m_tangents.begin(),
                                       m_tangents.begin() +
                                           static_cast<std::ptrdiff_t>(request.indices.size()));
    }
    int calls = 0;

private:
    std::vector<core::Vec4> m_tangents;
};

// Two triangles sharing vertices 0 and 2, with a material that has a normal map.
ModelData normal_mapped_square() {
    ModelData data;
    data.vertices.resize(4);
    data.vertices[3].position = core::Vec3{1.0f, 0.0f, 0.0f};
    data.indices = {0, 1, 2, 0, 2, 3};
    data.materials.push_back(ModelMaterialData{.normal_image = 0});
    data.parts.push_back(ModelPart{.first_index = 0, .index_count = 6, .material = 0, .bounds = {}});
    return data;
}

} // namespace

TEST_CASE("generate_tangents gives each vertex its tangent, copying vertices on seams") {
    ModelData data = normal_mapped_square();
    const core::Vec4 along_x{1.0f, 0.0f, 0.0f, 1.0f};
    const core::Vec4 mirrored{-1.0f, 0.0f, 0.0f, -1.0f};
    // The second triangle's texture is mirrored, so the vertices it shares need copies.
    ListedTangents generator({along_x, along_x, along_x, mirrored, mirrored, mirrored});
    REQUIRE(generate_tangents(data, generator).has_value());

    REQUIRE(data.vertices.size() == 6);
    CHECK(data.indices == std::vector<std::uint32_t>{0, 1, 2, 4, 5, 3});
    CHECK(data.vertices[0].tangent.x == 1.0f);
    CHECK(data.vertices[3].tangent.x == -1.0f);
    CHECK(data.vertices[4].tangent.w == -1.0f);
    CHECK(data.vertices[4].position.x == data.vertices[0].position.x);
    CHECK(data.vertices[5].tangent.w == -1.0f);
}

TEST_CASE("generate_tangents leaves parts without normal maps, or with tangents, alone") {
    ListedTangents generator(std::vector<core::Vec4>(6, core::Vec4{1.0f, 0.0f, 0.0f, 1.0f}));

    ModelData plain = normal_mapped_square();
    plain.materials[0].normal_image = -1;
    REQUIRE(generate_tangents(plain, generator).has_value());

    ModelData given = normal_mapped_square();
    for (ModelVertex& vertex : given.vertices) {
        vertex.tangent = core::Vec4{0.0f, 1.0f, 0.0f, 1.0f};
    }
    REQUIRE(generate_tangents(given, generator).has_value());

    CHECK(generator.calls == 0);
    CHECK(plain.vertices[0].tangent.w == 0.0f);
    CHECK(given.vertices[0].tangent.y == 1.0f);
}

namespace {

// A skinned triangle on a two-joint chain under an armature node, as Blender exports one, with a
// step-interpolated quarter turn of the child joint at one second, and an unskinned triangle
// hanging from the child joint.
std::vector<std::byte> skinned_glb() {
    std::vector<std::byte> binary;
    append<float>(binary, k_positions);                                         // 0, 36 bytes.
    append<float>(binary, k_normals);                                           // 36.
    append<float>(binary, k_uvs);                                               // 72.
    constexpr std::uint8_t k_joints[] = {0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0};   // 96.
    append<std::uint8_t>(binary, k_joints);
    constexpr float k_weights[] = {1, 0, 0, 0, 0.5f, 0.5f, 0, 0, 1, 0, 0, 0};   // 108.
    append<float>(binary, k_weights);
    append<std::uint16_t>(binary, k_indices);                                   // 156, then 2 pad.
    binary.push_back(std::byte{0});
    binary.push_back(std::byte{0});
    constexpr float k_inverse_bind[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, -5, 1,
                                        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, -5, 1}; // 164.
    append<float>(binary, k_inverse_bind);
    constexpr float k_times[] = {0, 1};                                         // 292.
    append<float>(binary, k_times);
    const float half = std::sqrt(0.5f);
    const float rotations[] = {0, 0, 0, 1, 0, 0, half, half};                   // 300.
    append<float>(binary, std::span<const float>(rotations));

    const std::string json = R"({"asset":{"version":"2.0"},"scene":0,
"scenes":[{"nodes":[0,1]}],
"nodes":[{"mesh":0,"skin":0},{"name":"Armature","translation":[0,0,5],"children":[2]},
{"name":"root","children":[3]},{"name":"tip","translation":[0,1,0],"children":[4]},{"mesh":1}],
"skins":[{"joints":[2,3],"inverseBindMatrices":6}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2,"JOINTS_0":3,"WEIGHTS_0":4},"indices":5}]},
{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":5}]}],
"animations":[{"name":"bend","samplers":[{"input":7,"output":8,"interpolation":"STEP"}],
"channels":[{"sampler":0,"target":{"node":3,"path":"rotation"}}]}],
"buffers":[{"byteLength":332}],
"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},
{"buffer":0,"byteOffset":72,"byteLength":24},{"buffer":0,"byteOffset":96,"byteLength":12},
{"buffer":0,"byteOffset":108,"byteLength":48},{"buffer":0,"byteOffset":156,"byteLength":6},
{"buffer":0,"byteOffset":164,"byteLength":128},{"buffer":0,"byteOffset":292,"byteLength":8},
{"buffer":0,"byteOffset":300,"byteLength":32}],
"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},
{"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"},
{"bufferView":3,"componentType":5121,"count":3,"type":"VEC4"},
{"bufferView":4,"componentType":5126,"count":3,"type":"VEC4"},
{"bufferView":5,"componentType":5123,"count":3,"type":"SCALAR"},
{"bufferView":6,"componentType":5126,"count":2,"type":"MAT4"},
{"bufferView":7,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},
{"bufferView":8,"componentType":5126,"count":2,"type":"VEC4"}]})";
    return make_glb(json, binary);
}

std::uint32_t joint_named(const ModelData& model, std::string_view name) {
    const auto found = std::ranges::find(model.skeleton.names, name);
    REQUIRE(found != model.skeleton.names.end());
    return static_cast<std::uint32_t>(found - model.skeleton.names.begin());
}

} // namespace

TEST_CASE("parse_glb reads a skeleton from a skin's joints and the nodes above them") {
    const core::Result<ModelData> model = parse_glb(skinned_glb());
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    const ModelData& data = model.value();

    REQUIRE(data.skeleton.parents.size() == 3);
    const std::uint32_t armature = joint_named(data, "Armature");
    const std::uint32_t root = joint_named(data, "root");
    const std::uint32_t tip = joint_named(data, "tip");
    CHECK(data.skeleton.parents[armature] == -1);
    CHECK(data.skeleton.parents[root] == static_cast<std::int32_t>(armature));
    CHECK(data.skeleton.parents[tip] == static_cast<std::int32_t>(root));

    // At rest, the tip is 1 above the root, which the armature moves 5 along Z.
    const std::vector<core::Mat4> rest = rest_model_space(data.skeleton);
    const core::Vec3 tip_at = core::transform_point(rest[tip], core::Vec3{});
    CHECK(tip_at.y == Approx(1.0f));
    CHECK(tip_at.z == Approx(5.0f));
}

TEST_CASE("parse_glb keeps a skinned mesh in its own space, with joints and weights") {
    const core::Result<ModelData> model = parse_glb(skinned_glb());
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    const ModelData& data = model.value();

    REQUIRE(data.parts.size() == 2);
    const ModelPart& skinned = data.parts[0];
    CHECK(skinned.skin == 0);
    REQUIRE(data.skins.size() == 2);
    CHECK(data.skins[0].joints ==
          std::vector<std::uint32_t>{joint_named(data, "root"), joint_named(data, "tip")});
    // The skin's own matrices bind it where the armature put it: no node transform is baked in.
    CHECK(data.vertices[1].position.x == Approx(1.0f));
    CHECK(data.vertices[1].position.z == Approx(0.0f));
    // Half and half, as bytes that add up to 255.
    CHECK(data.vertices[1].joints[1] == 1);
    CHECK(data.vertices[1].weights[0] + data.vertices[1].weights[1] == 255);
    CHECK(data.vertices[0].weights[0] == 255);

    // Skinned at rest, the mesh is where the armature bound it.
    std::vector<core::Mat4> skinning;
    skinning_matrices(data.skins[0], rest_model_space(data.skeleton), skinning);
    const core::Vec3 bound = core::transform_point(skinning[1], data.vertices[2].position);
    CHECK(bound.y == Approx(1.0f));
}

// Counts so large that their sizes in bytes overflow to something small (ADR 0139).
TEST_CASE("parse_glb refuses counts that reach past the file's data") {
    const std::string node = R"({"mesh":0})";
    const std::string good = model_json(node, k_attributes);
    REQUIRE(parse_glb(make_glb(good, triangle_binary())).has_value());

    const auto replaced = [](std::string text, std::string_view from, std::string_view to) {
        REQUIRE(text.find(from) != std::string::npos);
        for (std::size_t at = text.find(from); at != std::string::npos;
             at = text.find(from, at + to.size())) {
            text.replace(at, from.size(), to);
        }
        return text;
    };
    SUBCASE("in an accessor") {
        std::string json = replaced(good, R"("count":3,"type":"VEC)",
                                    R"("count":4611686018427387904,"type":"VEC)");
        CHECK_FALSE(parse_glb(make_glb(json, triangle_binary())).has_value());
    }
    SUBCASE("in a sparse accessor") {
        const std::string json = replaced(
            good, R"({"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"})",
            R"({"bufferView":1,"componentType":5126,"count":3,"type":"VEC3","sparse":{
"count":4611686018427387904,"indices":{"bufferView":0,"componentType":5125},
"values":{"bufferView":1}}})");
        CHECK_FALSE(parse_glb(make_glb(json, triangle_binary())).has_value());
    }
}

TEST_CASE("parse_glb refuses a skin with fewer inverse bind matrices than joints") {
    std::vector<std::byte> file = skinned_glb();
    constexpr std::string_view k_two = R"("count":2,"type":"MAT4")";
    const auto text = std::as_bytes(std::span(k_two));
    const auto found = std::ranges::search(file, text);
    REQUIRE_FALSE(found.empty());
    *(found.begin() + 8) = std::byte{'1'};
    CHECK_FALSE(parse_glb(file).has_value());
}

TEST_CASE("parse_glb gives a mesh hanging from a joint a rigid skin") {
    const core::Result<ModelData> model = parse_glb(skinned_glb());
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    const ModelData& data = model.value();
    const ModelPart& rigid = data.parts[1];
    REQUIRE(rigid.skin == 1);
    CHECK(data.skins[1].joints == std::vector<std::uint32_t>{joint_named(data, "tip")});
    // Its vertices are in the model's space, as it rests: under the tip, 1 up and 5 along Z.
    const ModelVertex& vertex = data.vertices[data.indices[rigid.first_index]];
    CHECK(vertex.position.y == Approx(1.0f));
    CHECK(vertex.position.z == Approx(5.0f));
    CHECK(vertex.weights[0] == 255);
}

TEST_CASE("parse_glb reads animations, turning step keys into linear ones") {
    const core::Result<ModelData> model = parse_glb(skinned_glb());
    REQUIRE_MESSAGE(model.has_value(), model.error().message);
    const ModelData& data = model.value();
    REQUIRE(data.clips.size() == 1);
    const ModelClip& bend = data.clips[0];
    CHECK(bend.name == "bend");
    CHECK(bend.duration == Approx(1.0f));
    REQUIRE(bend.tracks.size() == 3);
    const animation::JointTrack& tip = bend.tracks[joint_named(data, "tip")];
    // The first value holds until just before one second, then the second.
    REQUIRE(tip.rotations.size() == 3);
    CHECK(tip.rotations[1].time < 1.0f);
    CHECK(tip.rotations[1].time > 0.99f);
    CHECK(tip.rotations[1].value.w == Approx(1.0f));
    CHECK(tip.rotations[2].value.z == Approx(std::sqrt(0.5f)));
    CHECK(bend.tracks[joint_named(data, "root")].rotations.empty());
}

TEST_CASE("create_model_asset keeps a skinned part's per-joint boxes and its rest pose") {
    const core::Result<ModelData> model = parse_glb(skinned_glb());
    REQUIRE(model.has_value());
    FakeDeviceState state;
    FakeDevice device(state);
    const core::Result<ModelAsset> asset = create_model_asset(device, model.value());
    REQUIRE(asset.has_value());
    // Both joints move a vertex of the skinned triangle.
    CHECK(asset.value().parts[0].joint_bounds.size() == 2);
    REQUIRE(asset.value().rest_skinning.size() == 2);
    CHECK(asset.value().rest_skinning[0].size() == 2);
    CHECK(asset.value().clips.size() == 1);
}

namespace {

// Two parts, each with distinct indices, so a version put in the wrong place shows.
ModelData two_parts() {
    ModelData data;
    data.vertices.resize(6);
    for (std::uint32_t triangle = 0; triangle < 200; ++triangle) {
        data.indices.insert(data.indices.end(), {0, 1, 2});
    }
    for (std::uint32_t triangle = 0; triangle < 100; ++triangle) {
        data.indices.insert(data.indices.end(), {3, 4, 5});
    }
    data.parts.push_back(ModelPart{.first_index = 0, .index_count = 600, .material = 0, .bounds = {}});
    data.parts.push_back(
        ModelPart{.first_index = 600, .index_count = 300, .material = 0, .bounds = {}});
    return data;
}

std::vector<std::byte> bytes_of(std::string_view text) {
    std::vector<std::byte> bytes(text.size());
    std::memcpy(bytes.data(), text.data(), text.size());
    return bytes;
}

} // namespace

TEST_CASE("Cooked levels of detail give the same versions as making them") {
    const std::vector<std::byte> source = bytes_of("a model file");
    ModelData made = two_parts();
    HalvingSimplifier simplifier;
    REQUIRE(generate_lods(made, simplifier).has_value());
    const std::vector<std::byte> cooked = write_cooked_lods(made, source, {});

    ModelData loaded = two_parts();
    REQUIRE(apply_cooked_lods(loaded, cooked, source, {}).has_value());
    CHECK(loaded.indices == made.indices);
    REQUIRE(loaded.parts.size() == 2);
    for (std::size_t part = 0; part < 2; ++part) {
        REQUIRE(loaded.parts[part].lods.size() == made.parts[part].lods.size());
        for (std::size_t lod = 0; lod < made.parts[part].lods.size(); ++lod) {
            CHECK(loaded.parts[part].lods[lod].first_index == made.parts[part].lods[lod].first_index);
            CHECK(loaded.parts[part].lods[lod].index_count == made.parts[part].lods[lod].index_count);
            CHECK(loaded.parts[part].lods[lod].error == made.parts[part].lods[lod].error);
        }
    }
    CHECK(cooked_lods_path("assets:/models/ball.glb") == "assets:/models/ball.lods");
    CHECK(cooked_lods_path("assets:/models.v2/ball") == "assets:/models.v2/ball.lods");
}

TEST_CASE("Cooked levels of detail are refused when anything they were made from changed") {
    const std::vector<std::byte> source = bytes_of("a model file");
    ModelData made = two_parts();
    HalvingSimplifier simplifier;
    REQUIRE(generate_lods(made, simplifier).has_value());
    const std::vector<std::byte> cooked = write_cooked_lods(made, source, {});

    const auto refused = [&](ModelData data, std::span<const std::byte> file,
                             std::span<const std::byte> from, const LodOptions& options) {
        const std::size_t indices = data.indices.size();
        const bool failed = !apply_cooked_lods(data, file, from, options).has_value();
        // Nothing is changed when refused.
        CHECK(data.indices.size() == indices);
        CHECK(data.parts[0].lods.empty());
        return failed;
    };
    // Another model file.
    CHECK(refused(two_parts(), cooked, bytes_of("a model file!"), {}));
    CHECK(refused(two_parts(), cooked, bytes_of("a model filE"), {}));
    // Other [lods] settings.
    CHECK(refused(two_parts(), cooked, source, LodOptions{.levels = 2}));
    // Read differently: another vertex count, or another part.
    ModelData more_vertices = two_parts();
    more_vertices.vertices.resize(7);
    CHECK(refused(more_vertices, cooked, source, {}));
    ModelData other_part = two_parts();
    other_part.parts[1].index_count = 297;
    CHECK(refused(other_part, cooked, source, {}));
    // Cut short, or not a cooked file.
    CHECK(refused(two_parts(), std::span(cooked).first(cooked.size() - 4), source, {}));
    CHECK(refused(two_parts(), bytes_of("DLOD but not really"), source, {}));
    // An index past the vertices.
    std::vector<std::byte> broken = cooked;
    const std::uint32_t far = 1000;
    std::memcpy(broken.data() + broken.size() - 4, &far, 4);
    CHECK(refused(two_parts(), broken, source, {}));
}

TEST_CASE("read_lod_options reads [lods], cook included") {
    const auto read = [](std::string_view text) {
        return read_lod_options(core::Config::parse(text).value());
    };
    const auto defaults = read("");
    REQUIRE(defaults.has_value());
    CHECK(defaults.value().levels == 3);
    CHECK(defaults.value().cook);
    const auto set = read("[lods]\nlevels = 2\ncook = false");
    REQUIRE(set.has_value());
    CHECK(set.value().levels == 2);
    CHECK_FALSE(set.value().cook);
    CHECK_FALSE(read("[lods]\ncook = 1").has_value());
    CHECK_FALSE(read("[lods]\nlevels = 9").has_value());
}

namespace {

// A model with clips "walk" and "jump", each with `cooked` bytes, and none of its own geometry.
ModelData clips_model() {
    ModelData data;
    data.clips.push_back(ModelClip{.name = "walk", .duration = 1.0f});
    data.clips.push_back(ModelClip{.name = "jump", .duration = 0.5f});
    data.clips[0].cooked = {std::byte{1}, std::byte{2}, std::byte{3}};
    data.clips[1].cooked = {std::byte{4}};
    return data;
}

} // namespace

TEST_CASE("Cooked clips give each clip its bytes and the model their form") {
    const std::vector<std::byte> source{std::byte{7}, std::byte{8}};
    const std::vector<std::byte> cooked =
        write_cooked_clips(clips_model(), source, "ozz-animation 0.17 archive 1");

    ModelData read = clips_model();
    for (ModelClip& clip : read.clips) {
        clip.cooked.clear();
    }
    REQUIRE(apply_cooked_clips(read, cooked, source).has_value());
    CHECK(read.cooked_clip_format == "ozz-animation 0.17 archive 1");
    CHECK(read.clips[0].cooked == clips_model().clips[0].cooked);
    CHECK(read.clips[1].cooked == clips_model().clips[1].cooked);

    CHECK(cooked_clips_path("assets:/models/walker.glb") == "assets:/models/walker.clips");
}

TEST_CASE("Cooked clips are refused when the model they were made from changed") {
    const std::vector<std::byte> source{std::byte{7}, std::byte{8}};
    const std::vector<std::byte> cooked = write_cooked_clips(clips_model(), source, "ozz 1");
    const auto refused = [&](ModelData data, std::span<const std::byte> file,
                             std::span<const std::byte> from) {
        data.clips[0].cooked.clear();
        const core::Result<void> applied = apply_cooked_clips(data, file, from);
        // Refused, the model is left as it was.
        CHECK(data.clips[0].cooked.empty());
        CHECK(data.cooked_clip_format.empty());
        return !applied.has_value();
    };
    // Another model file.
    const std::vector<std::byte> edited{std::byte{7}, std::byte{9}};
    CHECK(refused(clips_model(), cooked, edited));
    // A clip renamed, or one more.
    ModelData renamed = clips_model();
    renamed.clips[1].name = "leap";
    CHECK(refused(renamed, cooked, source));
    ModelData more = clips_model();
    more.clips.push_back(ModelClip{.name = "run", .duration = 1.0f});
    CHECK(refused(more, cooked, source));
    // Cut short, or not a clips file at all.
    CHECK(refused(clips_model(), std::span(cooked).first(cooked.size() - 1), source));
    CHECK(refused(clips_model(), source, source));
}

TEST_CASE("read_clip_options reads [clips]") {
    const auto read = [](std::string_view text) {
        return read_clip_options(core::Config::parse(text).value());
    };
    const auto defaults = read("");
    REQUIRE(defaults.has_value());
    CHECK(defaults.value().cook);
    CHECK(defaults.value().tolerance == 0.0f);
    const auto set = read("[clips]\ncook = false\ntolerance = 0.0005");
    REQUIRE(set.has_value());
    CHECK_FALSE(set.value().cook);
    CHECK(set.value().tolerance == doctest::Approx(0.0005f));
    CHECK_FALSE(read("[clips]\ncook = 1").has_value());
    CHECK_FALSE(read("[clips]\ntolerance = 0.5").has_value());
    CHECK_FALSE(read("[clips]\ntolerance = -0.001").has_value());
}

namespace {

// The triangle with a color for each vertex, as Blender exports painted ones.
std::vector<std::byte> colored_triangle(const std::string& material_name) {
    std::string json =
        model_json(R"({"mesh":0})", R"({"POSITION":0,"NORMAL":1,"TEXCOORD_0":2,"COLOR_0":4})");
    const auto replace = [&](std::string_view from, std::string_view to) {
        const std::size_t at = json.find(from);
        REQUIRE(at != std::string::npos);
        json.replace(at, from.size(), to);
    };
    replace(R"("byteLength":6})",
            R"("byteLength":6},{"buffer":0,"byteOffset":104,"byteLength":12})");
    replace(R"("count":3,"type":"SCALAR"})",
            R"("count":3,"type":"SCALAR"},
{"bufferView":4,"componentType":5121,"normalized":true,"count":3,"type":"VEC4"})");
    replace(R"("byteLength":104)", R"("byteLength":116)");
    replace(R"({"pbrMetallicRoughness")",
            std::format(R"({{"name":"{}","pbrMetallicRoughness")", material_name));
    std::vector<std::byte> binary = triangle_binary();
    binary.resize(104);
    constexpr std::uint8_t k_colors[] = {255, 0, 0, 255, 0, 128, 0, 255, 10, 20, 30, 40};
    append<std::uint8_t>(binary, k_colors);
    return make_glb(std::move(json), binary);
}

ModelData with_materials(std::vector<std::string> names) {
    ModelData data;
    for (std::string& name : names) {
        data.materials.push_back(ModelMaterialData{.name = std::move(name)});
    }
    return data;
}

} // namespace

TEST_CASE("parse_glb reads vertex colors and materials' names, for material shaders (ADR 0143)") {
    const auto model = parse_glb(colored_triangle("leaves.001"));
    REQUIRE(model.has_value());
    REQUIRE(model.value().vertices.size() == 3);
    CHECK(model.value().vertices[0].joints == std::array<std::uint8_t, 4>{255, 0, 0, 255});
    CHECK(model.value().vertices[1].joints == std::array<std::uint8_t, 4>{0, 128, 0, 255});
    CHECK(model.value().vertices[2].joints == std::array<std::uint8_t, 4>{10, 20, 30, 40});
    REQUIRE(model.value().materials.size() == 1);
    CHECK(model.value().materials[0].name == "leaves.001");

    // White without colors.
    const auto plain =
        parse_glb(make_glb(model_json(R"({"mesh":0})", k_attributes), triangle_binary()));
    REQUIRE(plain.has_value());
    CHECK(plain.value().vertices[0].joints == std::array<std::uint8_t, 4>{255, 255, 255, 255});
}

TEST_CASE("A model's material files are beside it") {
    CHECK(materials_path("assets:/models/tree.glb") == "assets:/models/tree.materials.toml");
    CHECK(materials_path("tree") == "tree.materials.toml");
    CHECK(folder_materials_path("assets:/models/tree.glb") == "assets:/models/materials.toml");
    CHECK(folder_materials_path("tree.glb") == "materials.toml");
}

TEST_CASE("Material files give materials their shaders, the model's file first") {
    ModelData data = with_materials({"leaves", "leaves.001", "leaves.002", "bark", "stone", ""});
    const auto unknown = read_material_files(data,
                                             R"(
[leaves]
shader = "sway"
moves = 0.3
strength = 0.2
tip = [1.0, 0.5, 0.25]

["leaves.002"]
shader = "still"

[petals]
shader = "sway"
)",
                                             R"(
[leaves]
shader = "folder"

[bark]
shader = "moss"
alpha_mode = "mask"
double_sided = true

[elsewhere]
shader = "moss"
)");
    REQUIRE(unknown.has_value());
    // The folder's file is for other models too, so only the model's own names are told.
    CHECK(unknown.value() == std::vector<std::string>{"petals"});

    CHECK(data.materials[0].shader == "sway");
    CHECK(data.materials[0].shader_moves == doctest::Approx(0.3f));
    const MaterialParameters& parameters = data.materials[0].shader_parameters;
    REQUIRE(parameters.find("strength") != nullptr);
    CHECK(parameters.find("strength")->count == 1);
    REQUIRE(parameters.find("tip") != nullptr);
    CHECK(parameters.find("tip")->count == 3);
    CHECK(parameters.find("tip")->value.y == doctest::Approx(0.5f));
    CHECK(parameters.values().size() == 2);

    // Blender's copies use the first one's table, unless they have their own.
    CHECK(data.materials[1].shader == "sway");
    CHECK(data.materials[2].shader == "still");
    CHECK(data.materials[2].shader_parameters.empty());

    CHECK(data.materials[3].shader == "moss");
    CHECK(data.materials[3].alpha_mode == renderer::AlphaMode::Mask);
    CHECK(data.materials[3].double_sided);
    CHECK(data.materials[4].shader.empty());
    CHECK(data.materials[5].shader.empty());
}

TEST_CASE("A mistake in a material file leaves the materials alone, and says where it is") {
    for (const std::string_view mistake :
         {"shader = 3", "shader = \"a\"\nmoves = -1.0", "shader = \"a\"\nalpha_mode = \"soft\"",
          "shader = \"a\"\ndouble_sided = 1", "shader = \"a\"\nx = [1, 2, 3, 4, 5]",
          "shader = \"a\"\nx = \"red\"", "strength = 0.2", "shader ="}) {
        CAPTURE(mistake);
        ModelData data = with_materials({"bark", "leaves"});
        const auto result = read_material_files(
            data, std::format("[bark]\nshader = \"moss\"\n[leaves]\n{}\n", mistake), "");
        REQUIRE_FALSE(result.has_value());
        CHECK(data.materials[0].shader.empty());
    }
    ModelData data = with_materials({"leaves"});
    const auto folder = read_material_files(data, "", "[leaves");
    REQUIRE_FALSE(folder.has_value());
    CHECK(folder.error().message.find("the folder's material file") != std::string::npos);
}

namespace {

// One cluster for each triangle it is given.
class TriangleClusterer final : public mesh_clusterer::MeshClusterer {
public:
    core::Result<mesh_clusterer::Clusters>
    cluster(const mesh_clusterer::Request& request) override {
        CHECK(request.stride == sizeof(ModelVertex));
        mesh_clusterer::Clusters result;
        for (std::uint32_t at = 0; at < request.indices.size() / 3; ++at) {
            result.clusters.push_back({.first_vertex = at * 3,
                                       .first_triangle = at,
                                       .vertex_count = 3,
                                       .triangle_count = 1,
                                       .center = {1.0f, 2.0f, 3.0f},
                                       .radius = 4.0f});
            result.triangles.push_back({0, 1, 2});
        }
        result.vertices.assign(request.indices.begin(), request.indices.end());
        return result;
    }
};

} // namespace

TEST_CASE("make_clusters lays a model's detailed parts out for the graphics card (ADR 0194)") {
    ModelData data = triangles(5);
    data.parts[0].index_count = 6;
    data.parts.push_back(
        ModelPart{.first_index = 6, .index_count = 3, .material = 0, .bounds = {}});
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = 9, .material = 0, .bounds = {}});
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = 9, .material = 0, .bounds = {}});
    data.parts[3].skin = 0;
    TriangleClusterer clusterer;
    REQUIRE(make_clusters(data, clusterer, 2).has_value());

    // Not the one of a single triangle, nor the one that a skeleton moves.
    CHECK(data.parts[0].first_cluster == 0);
    CHECK(data.parts[0].cluster_count == 2);
    CHECK(data.parts[1].cluster_count == 0);
    CHECK(data.parts[2].first_cluster == 2);
    CHECK(data.parts[2].cluster_count == 3);
    CHECK(data.parts[3].cluster_count == 0);

    // Five clusters of three elements, 15 vertices in four and 5 triangles in two.
    const ModelClusters& clusters = data.clusters;
    CHECK(clusters.vertices_at == 15);
    CHECK(clusters.triangles_at == 19);
    REQUIRE(clusters.data.size() == 21);
    CHECK(clusters.data[0] == std::array{0x3f800000u, 0x40000000u, 0x40400000u, 0x40800000u});
    // The second part's follow the first's.
    CHECK(clusters.data[8] == std::array{6u, 2u, 3u, 1u});
    CHECK(clusters.data[15] == std::array{0u, 1u, 2u, 0u});
    CHECK(clusters.data[19][0] == (1u << 8 | 2u << 16));

    // Made again with nothing detailed enough, none are left.
    REQUIRE(make_clusters(data, clusterer, 100).has_value());
    CHECK(data.clusters.data.empty());
    CHECK(data.parts[0].cluster_count == 0);
}

namespace {

// The triangle with two shape keys: "smile", which lifts its second vertex by 1 and turns its
// normal, and a nameless one, which moves its third. A clip shows the first in full at 1 second,
// and leaves the other at its rest.
std::vector<std::byte> shaped_glb(const char* node = R"({"mesh":0})") {
    std::vector<std::byte> binary = triangle_binary();
    binary.resize(104);
    constexpr float k_lift[] = {0, 0, 0, 0, 1, 0, 0, 0, 0};
    constexpr float k_turn[] = {0, 0, 0, 1, 0, -1, 0, 0, 0};
    constexpr float k_other[] = {0, 0, 0, 0, 0, 0, 0, 0, 2};
    constexpr float k_times[] = {0, 1};
    constexpr float k_weights[] = {0, 0.25f, 1, 0.25f};
    append<float>(binary, k_lift);    // 104
    append<float>(binary, k_turn);    // 140
    append<float>(binary, k_other);   // 176
    append<float>(binary, k_times);   // 212
    append<float>(binary, k_weights); // 220
    return make_glb(
        std::format(
            R"({{"asset":{{"version":"2.0"}},"scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{}],
"meshes":[{{"weights":[0,0.25],"extras":{{"targetNames":["smile",""]}},"primitives":[{{"attributes":{},
"indices":3,"material":0,"targets":[{{"POSITION":4,"NORMAL":5}},{{"POSITION":6}}]}}]}}],
"materials":[{{}}],"buffers":[{{"byteLength":{}}}],
"animations":[{{"name":"grin","samplers":[{{"input":7,"output":8}}],
"channels":[{{"sampler":0,"target":{{"node":0,"path":"weights"}}}}]}}],
"bufferViews":[{{"buffer":0,"byteOffset":0,"byteLength":36}},
{{"buffer":0,"byteOffset":36,"byteLength":36}},{{"buffer":0,"byteOffset":72,"byteLength":24}},
{{"buffer":0,"byteOffset":96,"byteLength":6}},{{"buffer":0,"byteOffset":104,"byteLength":36}},
{{"buffer":0,"byteOffset":140,"byteLength":36}},{{"buffer":0,"byteOffset":176,"byteLength":36}},
{{"buffer":0,"byteOffset":212,"byteLength":8}},{{"buffer":0,"byteOffset":220,"byteLength":16}}],
"accessors":[{{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}},
{{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"}},
{{"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"}},
{{"bufferView":3,"componentType":5123,"count":3,"type":"SCALAR"}},
{{"bufferView":4,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[0,1,0]}},
{{"bufferView":5,"componentType":5126,"count":3,"type":"VEC3"}},
{{"bufferView":6,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[0,0,2]}},
{{"bufferView":7,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]}},
{{"bufferView":8,"componentType":5126,"count":4,"type":"SCALAR"}}]}})",
            node, k_attributes, binary.size()),
        binary);
}

} // namespace

TEST_CASE("parse_glb reads shape keys and the clips that show them") {
    const core::Result<ModelData> read = parse_glb(shaped_glb());
    REQUIRE_MESSAGE(read.has_value(), read.error().message);
    const ModelData& model = read.value();
    REQUIRE(model.shape_keys.size() == 2);
    CHECK(model.shape_keys[0].name == "smile");
    CHECK(model.shape_keys[0].weight == 0.0f);
    CHECK(model.shape_keys[1].name == "key 1");
    CHECK(model.shape_keys[1].weight == 0.25f);
    REQUIRE(model.shape_keys[0].moves.size() == 1);
    CHECK(model.shape_keys[0].moves[0].vertex == 1);
    CHECK(model.shape_keys[0].moves[0].position.y == Approx(1.0f));
    CHECK(model.shape_keys[0].moves[0].normal.x == Approx(1.0f));
    CHECK(model.shape_keys[0].moves[0].normal.z == Approx(-1.0f));
    REQUIRE(model.shape_keys[1].moves.size() == 1);
    CHECK(model.shape_keys[1].moves[0].vertex == 2);
    CHECK(model.parts[0].reshapes);

    REQUIRE(model.clips.size() == 1);
    CHECK(model.clips[0].name == "grin");
    CHECK(model.clips[0].duration == 1.0f);
    REQUIRE(model.clips[0].shape_tracks.size() == 1); // The other stays at its rest.
    CHECK(model.clips[0].shape_tracks[0].key == 0);
    REQUIRE(model.clips[0].shape_tracks[0].keys.size() == 2);
    CHECK(model.clips[0].shape_tracks[0].keys[1].time == 1.0f);
    CHECK(model.clips[0].shape_tracks[0].keys[1].value == 1.0f);

    SUBCASE("with the node's transform and its own weights") {
        const auto turned = parse_glb(
            shaped_glb(R"({"mesh":0,"scale":[2,3,1],"translation":[5,0,0],"weights":[0.5,0]})"));
        REQUIRE(turned.has_value());
        CHECK(turned.value().shape_keys[0].weight == 0.5f);
        CHECK(turned.value().shape_keys[0].moves[0].position.y == Approx(3.0f));
        CHECK(turned.value().shape_keys[0].moves[0].position.x == Approx(0.0f));
    }
    SUBCASE("and keeps them on the GPU apart from the rest") {
        ModelData both = model;
        // A part that no key moves, before the one that they do.
        both.vertices.insert(both.vertices.begin(), 3, ModelVertex{});
        for (ModelShapeKey& key : both.shape_keys) {
            for (shape_keys::Move& move : key.moves) {
                move.vertex += 3;
            }
        }
        both.indices = {0, 1, 2, 3, 4, 5, 5, 4, 3};
        both.parts = {ModelPart{.index_count = 3, .bounds = {}},
                      ModelPart{.first_index = 3,
                                .index_count = 3,
                                .bounds = {},
                                .lods = {{.first_index = 6, .index_count = 3}},
                                .reshapes = true}};
        FakeDeviceState state;
        FakeDevice device(state);
        const core::Result<ModelAsset> asset = create_model_asset(device, both);
        REQUIRE(asset.has_value());
        CHECK(asset.value().shape_indices.has_value());
        const ModelShapes& shapes = asset.value().shapes;
        CHECK(shapes.vertices.size() == 3);
        CHECK(shapes.vertices[1].position.x == 1.0f);
        REQUIRE(shapes.parts.size() == 2);
        CHECK(shapes.parts[1].first_index == 0);
        REQUIRE(shapes.parts[1].lods.size() == 1);
        CHECK(shapes.parts[1].lods[0].first_index == 3);
        CHECK(shapes.keys[0].moves[0].vertex == 1);
        // The box has room for each key.
        CHECK(asset.value().parts[1].bounds.max.y == Approx(1.0f));
        CHECK(asset.value().parts[1].bounds.max.z == Approx(2.0f));
    }
}

TEST_CASE("A model whose shape keys move more than a frame can change stays at rest") {
    ModelData data;
    data.vertices.resize(rhi::k_max_frame_vertex_bytes / sizeof(ModelVertex) + 3);
    for (std::uint32_t i = 0; i < data.vertices.size() / 3 * 3; ++i) {
        data.indices.push_back(i);
    }
    data.materials.emplace_back();
    data.parts.push_back(ModelPart{.index_count = static_cast<std::uint32_t>(data.indices.size()),
                                   .bounds = {},
                                   .reshapes = true});
    data.shape_keys.push_back({.name = "smile", .moves = {{.vertex = 0}}});
    FakeDeviceState state;
    FakeDevice device(state);
    const core::Result<ModelAsset> asset = create_model_asset(device, data);
    REQUIRE(asset.has_value());
    CHECK(asset.value().shapes.keys.empty());
    CHECK_FALSE(asset.value().shape_indices.has_value());
}

TEST_CASE("generate_tangents has shape keys move its copies too") {
    ModelData data = normal_mapped_square();
    data.shape_keys.push_back(
        {.name = "up",
         .moves = {{.vertex = 0, .position = {0.0f, 1.0f, 0.0f}}, {.vertex = 1, .position = {}}}});
    const core::Vec4 along_x{1.0f, 0.0f, 0.0f, 1.0f};
    const core::Vec4 mirrored{-1.0f, 0.0f, 0.0f, -1.0f};
    ListedTangents generator({along_x, along_x, along_x, mirrored, mirrored, mirrored});
    REQUIRE(generate_tangents(data, generator).has_value());
    REQUIRE(data.shape_keys[0].moves.size() == 3);
    CHECK(data.shape_keys[0].moves[2].vertex == 4);
    CHECK(data.shape_keys[0].moves[2].position.y == 1.0f);
}
