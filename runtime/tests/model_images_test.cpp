#include "dream/runtime/model.h"
#include "dream/runtime/model_images.h"
#include "test_models.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;

namespace {

// A KTX2 file as far as anything here looks: the identifier, and bytes to tell it by.
std::vector<std::byte> ktx2_file(std::size_t size, unsigned char fill) {
    constexpr unsigned char k_identifier[] = {0xAB, 'K',  'T',  'X',  ' ',  '2',
                                              '0',  0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<std::byte> file(std::max(size, sizeof(k_identifier)), std::byte{fill});
    std::memcpy(file.data(), k_identifier, sizeof(k_identifier));
    return file;
}

// Bytes standing in for a PNG or JPEG, which nothing here decodes.
std::vector<std::byte> bytes_of(std::size_t size, unsigned char fill) {
    return std::vector<std::byte>(size, std::byte{fill});
}

struct View {
    std::vector<std::byte> bytes;
    std::string name;
};

// The triangle, with images among its other data: the first before the geometry, the others after
// it. `materials` is glTF JSON. Image N is texture N.
std::vector<std::byte> model_with_images(const std::vector<View>& images,
                                         const std::string& materials,
                                         const std::string& first_mime = "image/png") {
    std::vector<std::byte> binary;
    std::string views;
    std::string image_json;
    std::string textures;
    const auto add_view = [&](std::span<const std::byte> bytes) {
        while (binary.size() % 4 != 0) {
            binary.push_back(std::byte{0});
        }
        // The first view leaves byteOffset out, as glTF allows for 0.
        views += binary.empty() ? std::format(R"({{"buffer":0,"byteLength":{}}})", bytes.size())
                                : std::format(R"(,{{"buffer":0,"byteLength":{},"byteOffset":{}}})",
                                              bytes.size(), binary.size());
        binary.insert(binary.end(), bytes.begin(), bytes.end());
    };
    const auto add_image = [&](std::size_t index, std::size_t view) {
        const std::string comma = index == 0 ? "" : ",";
        image_json += std::format(R"({}{{"bufferView":{},"mimeType":"{}","name":"{}"}})", comma,
                                  view, index == 0 ? first_mime : "image/jpeg", images[index].name);
        textures += std::format(R"({}{{"source":{}}})", comma, index);
    };
    add_view(images[0].bytes);
    add_image(0, 0);
    add_view(std::as_bytes(std::span(k_positions)));
    add_view(std::as_bytes(std::span(k_normals)));
    add_view(std::as_bytes(std::span(k_uvs)));
    add_view(std::as_bytes(std::span(k_indices)));
    for (std::size_t index = 1; index < images.size(); ++index) {
        add_view(images[index].bytes);
        add_image(index, 4 + index);
    }
    // A key the engine doesn't know, with brackets and quotes in it, must be kept.
    return make_glb(
        std::format(
            R"({{"asset":{{"version":"2.0","generator":"a \"b]}} c"}},"extras":{{"bufferViews":[1,{{}}]}},
"scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{{"mesh":0}}],
"meshes":[{{"primitives":[{{"attributes":{{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2}},"indices":3,"material":0}}]}}],
"materials":[{}],"textures":[{}],"images":[ {} ],
"accessors":[{{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}},
{{"bufferView":2,"componentType":5126,"count":3,"type":"VEC3"}},
{{"bufferView":3,"componentType":5126,"count":3,"type":"VEC2"}},
{{"bufferView":4,"componentType":5123,"count":3,"type":"SCALAR"}}],
"bufferViews":[ {} ],"buffers":[{{"byteLength":{}}}]}})",
            materials, textures, image_json, views, binary.size()),
        binary);
}

constexpr const char* k_every_use =
    R"({"name":"rock","normalTexture":{"index":1},"occlusionTexture":{"index":2},
"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":2}}})";

} // namespace

TEST_CASE("embedded_images tells what the materials read each image as (ADR 0144)") {
    const std::vector<View> views{{bytes_of(7, 1), "color"},
                                  {bytes_of(9, 2), "normal"},
                                  {bytes_of(5, 3), "orm"},
                                  {bytes_of(3, 4), "unused"}};
    const std::vector<std::byte> model = model_with_images(views, k_every_use);

    const auto images = embedded_images(model);
    REQUIRE(images.has_value());
    REQUIRE(images.value().size() == 4);
    const ModelImageUse uses[] = {ModelImageUse::Color, ModelImageUse::Normal,
                                  ModelImageUse::Linear, ModelImageUse::None};
    for (std::size_t index = 0; index < 4; ++index) {
        CAPTURE(index);
        CHECK(images.value()[index].use == uses[index]);
        CHECK(images.value()[index].name == views[index].name);
        CHECK(std::ranges::equal(images.value()[index].file, views[index].bytes));
    }
}

TEST_CASE("embedded_images notices an image read in ways no one cooked image fits") {
    const std::vector<View> views{{bytes_of(8, 1), "both"}, {bytes_of(8, 2), "data"}};
    // The first is colors and data; the second a normal map and roughness, which is only data.
    const auto images = embedded_images(model_with_images(
        views,
        R"({"emissiveTexture":{"index":0},"normalTexture":{"index":1},"occlusionTexture":{"index":0},
"pbrMetallicRoughness":{"metallicRoughnessTexture":{"index":1}}})"));
    REQUIRE(images.has_value());
    CHECK(images.value()[0].use == ModelImageUse::Mixed);
    CHECK(images.value()[1].use == ModelImageUse::Linear);
}

TEST_CASE("replace_embedded_images swaps images and keeps the rest of the model") {
    // Sizes that aren't whole numbers of 4 bytes, smaller and larger than what they replace.
    const std::vector<View> views{
        {bytes_of(7, 1), "color"}, {bytes_of(90, 2), "normal"}, {bytes_of(5, 3), "orm"}};
    const std::vector<std::byte> model = model_with_images(views, k_every_use);
    const std::vector<std::byte> color = ktx2_file(61, 11);
    const std::vector<std::byte> normal = ktx2_file(14, 12);
    const std::vector<std::byte> orm = ktx2_file(33, 13);
    const std::vector<ImageReplacement> replacements{{6, orm}, {0, color}, {5, normal}};

    const auto packed = replace_embedded_images(model, replacements);
    REQUIRE(packed.has_value());
    CHECK(packed.value().size() % 4 == 0);

    const auto images = embedded_images(packed.value());
    REQUIRE(images.has_value());
    REQUIRE(images.value().size() == 3);
    CHECK(std::ranges::equal(images.value()[0].file, color));
    CHECK(std::ranges::equal(images.value()[1].file, normal));
    CHECK(std::ranges::equal(images.value()[2].file, orm));

    const auto read = parse_glb(packed.value());
    REQUIRE(read.has_value());
    const ModelData& data = read.value();
    REQUIRE(data.vertices.size() == 3);
    CHECK(data.vertices[1].position == core::Vec3{1, 0, 0});
    CHECK(data.vertices[2].normal == core::Vec3{0, 0, 1});
    CHECK(data.indices == std::vector<std::uint32_t>{0, 1, 2});
    CHECK(data.materials[0].name == "rock");
    CHECK(data.images[static_cast<std::size_t>(data.materials[0].image)].ktx2 == color);
    CHECK(data.images[static_cast<std::size_t>(data.materials[0].normal_image)].ktx2 == normal);

    // What the engine doesn't read is still there, to the letter.
    const std::string text(reinterpret_cast<const char*>(packed.value().data()),
                           packed.value().size());
    CHECK(text.find(R"("generator":"a \"b]} c"},"extras":{"bufferViews":[1,{}]})") !=
          std::string::npos);
    CHECK(text.find("image/png") == std::string::npos);
    CHECK(text.find("image/jpeg") == std::string::npos);
}

TEST_CASE("replace_embedded_images leaves the images it isn't given") {
    const std::vector<View> views{{bytes_of(7, 1), "color"}, {bytes_of(9, 2), "other"}};
    const std::vector<std::byte> model =
        model_with_images(views, R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})");
    CHECK(replace_embedded_images(model, {}).value() == model);

    const std::vector<std::byte> ktx2 = ktx2_file(40, 5);
    const std::vector<ImageReplacement> first{{0, ktx2}};
    const auto packed = replace_embedded_images(model, first);
    REQUIRE(packed.has_value());
    const auto images = embedded_images(packed.value());
    REQUIRE(images.has_value());
    CHECK(std::ranges::equal(images.value()[0].file, ktx2));
    CHECK(std::ranges::equal(images.value()[1].file, views[1].bytes));
}

TEST_CASE("replace_embedded_images refuses what isn't an image") {
    const std::vector<View> views{{bytes_of(16, 1), "color"}};
    const std::vector<std::byte> model =
        model_with_images(views, R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})");
    const std::vector<std::byte> ktx2 = ktx2_file(20, 5);
    const std::vector<std::byte> png = bytes_of(20, 5);

    CHECK_FALSE(
        replace_embedded_images(model, std::vector<ImageReplacement>{{1, ktx2}}).has_value());
    CHECK_FALSE(
        replace_embedded_images(model, std::vector<ImageReplacement>{{99, ktx2}}).has_value());
    CHECK_FALSE(
        replace_embedded_images(model, std::vector<ImageReplacement>{{0, png}}).has_value());
    CHECK_FALSE(replace_embedded_images(model, std::vector<ImageReplacement>{{0, ktx2}, {0, ktx2}})
                    .has_value());
    CHECK_FALSE(embedded_images(png).has_value());
    // A file cut short anywhere is refused or read, never read past.
    for (std::size_t size = 0; size < model.size(); size += 3) {
        const auto cut = std::span(model).first(size);
        (void)embedded_images(cut);
        (void)replace_embedded_images(cut, std::vector<ImageReplacement>{{0, ktx2}});
    }
}
