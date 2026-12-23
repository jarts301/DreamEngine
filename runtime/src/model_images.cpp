#include "dream/runtime/model_images.h"

#include "dream/runtime/model.h"
#include "dream/runtime/texture.h"

#include <cgltf.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace dream::runtime {
namespace {

constexpr std::uint32_t k_glb_magic = 0x46546C67;
constexpr std::uint32_t k_json_chunk = 0x4E4F534A;
constexpr std::uint32_t k_binary_chunk = 0x004E4942;
constexpr std::size_t k_header_size = 12;
constexpr std::size_t k_chunk_header_size = 8;

core::Error image_error(std::string message) {
    return core::Error{core::ErrorCode::ParseError, std::move(message)};
}

struct CgltfDeleter {
    void operator()(cgltf_data* data) const {
        cgltf_free(data);
    }
};
using GltfPointer = std::unique_ptr<cgltf_data, CgltfDeleter>;

std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t at) {
    std::uint32_t value = 0;
    std::memcpy(&value, bytes.data() + at, sizeof(value));
    return value;
}

void append_u32(std::vector<std::byte>& out, std::size_t value) {
    const auto narrow = static_cast<std::uint32_t>(value);
    const auto* const bytes = reinterpret_cast<const std::byte*>(&narrow);
    out.insert(out.end(), bytes, bytes + sizeof(narrow));
}

struct Glb {
    std::string_view json;
    std::span<const std::byte> binary;
    // What follows the binary chunk, which readers must ignore, kept as it is.
    std::span<const std::byte> rest;
    GltfPointer gltf;
};

core::Result<Glb> open_glb(std::span<const std::byte> model) {
    cgltf_options options{};
    options.type = cgltf_file_type_glb;
    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, model.data(), model.size(), &raw) != cgltf_result_success) {
        return image_error("The file is not a valid .glb model");
    }
    Glb glb{.json = {}, .binary = {}, .rest = {}, .gltf = GltfPointer(raw)};

    // cgltf checked the header and the first chunk; the rest is checked here.
    if (model.size() < k_header_size + k_chunk_header_size || read_u32(model, 0) != k_glb_magic) {
        return image_error("The file is not a valid .glb model");
    }
    const std::size_t end = std::min<std::size_t>(read_u32(model, 8), model.size());
    std::size_t at = k_header_size;
    const auto chunk = [&](std::uint32_t type) -> std::optional<std::span<const std::byte>> {
        if (at + k_chunk_header_size > end || read_u32(model, at + 4) != type) {
            return std::nullopt;
        }
        const std::size_t size = read_u32(model, at);
        if (size > end - at - k_chunk_header_size) {
            return std::nullopt;
        }
        const auto found = model.subspan(at + k_chunk_header_size, size);
        at += k_chunk_header_size + size;
        return found;
    };
    const auto json = chunk(k_json_chunk);
    if (!json.has_value()) {
        return image_error("The file is not a valid .glb model");
    }
    glb.json = std::string_view(reinterpret_cast<const char*>(json->data()), json->size());
    if (const auto binary = chunk(k_binary_chunk); binary.has_value()) {
        glb.binary = *binary;
    }
    if (at < end) {
        glb.rest = model.subspan(at, end - at);
    }
    return glb;
}

// A buffer view's bytes in the binary chunk, or none when it is in another buffer or reaches past
// the end.
struct Range {
    std::size_t begin = 0;
    std::size_t end = 0;
};
std::optional<Range> view_range(const Glb& glb, const cgltf_buffer_view& view) {
    const cgltf_data& gltf = *glb.gltf;
    if (view.buffer == nullptr || view.buffer != gltf.buffers || view.buffer->uri != nullptr ||
        view.offset > glb.binary.size() || view.size > glb.binary.size() - view.offset) {
        return std::nullopt;
    }
    return Range{.begin = view.offset, .end = view.offset + view.size};
}

// Just enough JSON to find where a value is in text cgltf has already read, so that everything
// else in it is kept to the letter. Positions are in the text; npos means it isn't there.
class JsonText {
public:
    explicit JsonText(std::string_view text) : m_text(text) {}

    [[nodiscard]] std::size_t skip_space(std::size_t at) const {
        while (at < m_text.size() && is_space(m_text[at])) {
            ++at;
        }
        return at;
    }

    // The end of the value that starts at `at`.
    [[nodiscard]] std::size_t value_end(std::size_t at) const {
        if (at >= m_text.size()) {
            return m_text.size();
        }
        if (m_text[at] == '"') {
            for (++at; at < m_text.size() && m_text[at] != '"'; ++at) {
                if (m_text[at] == '\\') {
                    ++at;
                }
            }
            return std::min(at + 1, m_text.size());
        }
        if (m_text[at] == '{' || m_text[at] == '[') {
            std::size_t depth = 0;
            while (at < m_text.size()) {
                const char c = m_text[at];
                if (c == '"') {
                    at = value_end(at);
                    continue;
                }
                ++at;
                if (c == '{' || c == '[') {
                    ++depth;
                } else if ((c == '}' || c == ']') && --depth == 0) {
                    break;
                }
            }
            return at;
        }
        while (at < m_text.size() && m_text[at] != ',' && m_text[at] != ']' && m_text[at] != '}' &&
               !is_space(m_text[at])) {
            ++at;
        }
        return at;
    }

    // Where the value of `key` starts in the object at `at`.
    [[nodiscard]] std::size_t member(std::size_t at, std::string_view key) const {
        if (at >= m_text.size() || m_text[at] != '{') {
            return std::string_view::npos;
        }
        at = skip_space(at + 1);
        while (at < m_text.size() && m_text[at] == '"') {
            const std::size_t key_end = value_end(at);
            const std::string_view name = m_text.substr(at + 1, key_end - at - 2);
            at = skip_space(key_end);
            at = skip_space(at + 1); // The colon.
            if (name == key) {
                return at;
            }
            at = skip_space(value_end(at));
            at = skip_space(at + 1); // The comma, or the end.
        }
        return std::string_view::npos;
    }

    // Where each element of the array at `at` starts.
    [[nodiscard]] std::vector<std::size_t> elements(std::size_t at) const {
        std::vector<std::size_t> found;
        if (at >= m_text.size() || m_text[at] != '[') {
            return found;
        }
        at = skip_space(at + 1);
        while (at < m_text.size() && m_text[at] != ']') {
            found.push_back(at);
            at = skip_space(value_end(at));
            if (at < m_text.size() && m_text[at] == ',') {
                at = skip_space(at + 1);
            }
        }
        return found;
    }

private:
    static bool is_space(char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }

    std::string_view m_text;
};

struct Edit {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string text;
};

// Sets `key` of the object at `object`, adding it when it isn't there.
void set_member(const JsonText& json, std::size_t object, std::string_view key, std::string value,
                std::vector<Edit>& edits) {
    if (const std::size_t at = json.member(object, key); at != std::string_view::npos) {
        edits.push_back(Edit{.begin = at, .end = json.value_end(at), .text = std::move(value)});
    } else {
        // Every object this is used on has other members, so a comma always follows.
        edits.push_back(Edit{
            .begin = object + 1, .end = object + 1, .text = std::format("\"{}\":{},", key, value)});
    }
}

} // namespace

core::Result<std::vector<EmbeddedImage>> embedded_images(std::span<const std::byte> model) {
    const core::Result<Glb> opened = open_glb(model);
    if (!opened.has_value()) {
        return opened.error();
    }
    const Glb& glb = opened.value();
    const cgltf_data& gltf = *glb.gltf;

    std::map<std::size_t, EmbeddedImage> by_view;
    for (cgltf_size index = 0; index < gltf.images_count; ++index) {
        const cgltf_image& image = gltf.images[index];
        if (image.buffer_view == nullptr) {
            continue;
        }
        const std::optional<Range> range = view_range(glb, *image.buffer_view);
        if (!range.has_value()) {
            return image_error("The model's image reaches past the file's data");
        }
        const auto view = static_cast<std::size_t>(image.buffer_view - gltf.buffer_views);
        by_view.try_emplace(
            view, EmbeddedImage{.view = view,
                                .file = glb.binary.subspan(range->begin, range->end - range->begin),
                                .name = image.name != nullptr ? std::string(image.name)
                                                              : std::format("image {}", index)});
    }

    // The same textures as parse_glb reads, for the same uses.
    const auto use = [&](const cgltf_texture_view& texture_view, ModelImageUse as) {
        const cgltf_texture* const texture = texture_view.texture;
        if (texture == nullptr) {
            return;
        }
        const cgltf_image* const image = texture->has_basisu && texture->basisu_image != nullptr
                                             ? texture->basisu_image
                                             : texture->image;
        if (image == nullptr || image->buffer_view == nullptr) {
            return;
        }
        ModelImageUse& now =
            by_view.at(static_cast<std::size_t>(image->buffer_view - gltf.buffer_views)).use;
        if (now == ModelImageUse::None || now == as) {
            now = as;
        } else if (now == ModelImageUse::Color || as == ModelImageUse::Color ||
                   now == ModelImageUse::Mixed) {
            now = ModelImageUse::Mixed;
        } else {
            now = ModelImageUse::Linear;
        }
    };
    for (cgltf_size index = 0; index < gltf.materials_count; ++index) {
        const cgltf_material& material = gltf.materials[index];
        if (material.has_pbr_metallic_roughness) {
            use(material.pbr_metallic_roughness.base_color_texture, ModelImageUse::Color);
            use(material.pbr_metallic_roughness.metallic_roughness_texture, ModelImageUse::Linear);
        }
        use(material.normal_texture, ModelImageUse::Normal);
        use(material.occlusion_texture, ModelImageUse::Linear);
        use(material.emissive_texture, ModelImageUse::Color);
    }

    std::vector<EmbeddedImage> images;
    images.reserve(by_view.size());
    for (auto& [view, image] : by_view) {
        images.push_back(std::move(image));
    }
    return images;
}

core::Result<std::vector<std::byte>>
replace_embedded_images(std::span<const std::byte> model,
                        std::span<const ImageReplacement> replacements) {
    if (replacements.empty()) {
        return std::vector<std::byte>(model.begin(), model.end());
    }
    const core::Result<Glb> opened = open_glb(model);
    if (!opened.has_value()) {
        return opened.error();
    }
    const Glb& glb = opened.value();
    const cgltf_data& gltf = *glb.gltf;

    // In the order they are in the file.
    struct Cut {
        Range range;
        std::size_t view = 0;
        std::span<const std::byte> ktx2;
    };
    std::vector<Cut> cuts;
    for (const ImageReplacement& replacement : replacements) {
        const auto of_image = [&](const cgltf_image& image) {
            return image.buffer_view == gltf.buffer_views + replacement.view;
        };
        if (replacement.view >= gltf.buffer_views_count ||
            std::none_of(gltf.images, gltf.images + gltf.images_count, of_image)) {
            return image_error(std::format("Buffer view {} holds no image", replacement.view));
        }
        const std::optional<Range> range = view_range(glb, gltf.buffer_views[replacement.view]);
        if (!range.has_value()) {
            return image_error("The model's image reaches past the file's data");
        }
        if (!is_ktx2(replacement.ktx2)) {
            return image_error("An image can only be replaced by a KTX2 file");
        }
        for (cgltf_size other = 0; other < gltf.buffer_views_count; ++other) {
            const cgltf_buffer_view& view = gltf.buffer_views[other];
            if (other != replacement.view && view.buffer == gltf.buffers &&
                view.offset < range->end && view.offset + view.size > range->begin) {
                return image_error("The model's image shares its bytes with something else");
            }
        }
        cuts.push_back(Cut{.range = *range, .view = replacement.view, .ktx2 = replacement.ktx2});
    }
    std::ranges::sort(cuts, {}, [](const Cut& cut) { return cut.range.begin; });

    // Each cooked image goes where its source was. It is padded so that what follows moves by a
    // whole number of 8 bytes, which keeps every view as aligned as it was.
    std::vector<std::byte> binary;
    std::size_t copied = 0;
    std::vector<std::pair<std::size_t, std::ptrdiff_t>> shifts; // From this old offset on, by this.
    std::map<std::size_t, std::size_t> new_offsets;
    for (const Cut& cut : cuts) {
        if (cut.range.begin < copied) {
            return image_error("An image is replaced twice");
        }
        const auto kept = glb.binary.subspan(copied, cut.range.begin - copied);
        binary.insert(binary.end(), kept.begin(), kept.end());
        new_offsets[cut.view] = binary.size();
        binary.insert(binary.end(), cut.ktx2.begin(), cut.ktx2.end());
        while (binary.size() % 8 != cut.range.end % 8) {
            binary.push_back(std::byte{0});
        }
        copied = cut.range.end;
        shifts.emplace_back(copied, static_cast<std::ptrdiff_t>(binary.size()) -
                                        static_cast<std::ptrdiff_t>(copied));
    }
    const auto kept = glb.binary.subspan(copied);
    binary.insert(binary.end(), kept.begin(), kept.end());
    const std::size_t buffer_size = binary.size();
    while (binary.size() % 4 != 0) {
        binary.push_back(std::byte{0});
    }

    // The same moves in the JSON.
    const JsonText json(glb.json);
    const std::size_t root = json.skip_space(0);
    const std::vector<std::size_t> buffers = json.elements(json.member(root, "buffers"));
    const std::vector<std::size_t> views = json.elements(json.member(root, "bufferViews"));
    const std::vector<std::size_t> images = json.elements(json.member(root, "images"));
    if (buffers.size() != gltf.buffers_count || views.size() != gltf.buffer_views_count ||
        images.size() != gltf.images_count) {
        return image_error("The model's JSON can't be followed");
    }
    std::vector<Edit> edits;
    set_member(json, buffers[0], "byteLength", std::to_string(buffer_size), edits);
    for (std::size_t index = 0; index < views.size(); ++index) {
        const cgltf_buffer_view& view = gltf.buffer_views[index];
        if (view.buffer != gltf.buffers) {
            continue;
        }
        std::size_t offset = view.offset;
        if (const auto moved = new_offsets.find(index); moved != new_offsets.end()) {
            offset = moved->second;
            const auto cut = std::ranges::find(cuts, index, &Cut::view);
            set_member(json, views[index], "byteLength", std::to_string(cut->ktx2.size()), edits);
        } else {
            for (const auto& [from, by] : shifts) {
                if (view.offset >= from) {
                    offset =
                        static_cast<std::size_t>(static_cast<std::ptrdiff_t>(view.offset) + by);
                }
            }
        }
        if (offset != view.offset) {
            set_member(json, views[index], "byteOffset", std::to_string(offset), edits);
        }
    }
    for (std::size_t index = 0; index < images.size(); ++index) {
        const cgltf_buffer_view* const view = gltf.images[index].buffer_view;
        if (view != nullptr &&
            new_offsets.contains(static_cast<std::size_t>(view - gltf.buffer_views))) {
            set_member(json, images[index], "mimeType", "\"image/ktx2\"", edits);
        }
    }
    std::ranges::stable_sort(edits, {}, &Edit::begin);
    std::string text;
    std::size_t at = 0;
    for (const Edit& edit : edits) {
        text += glb.json.substr(at, edit.begin - at);
        text += edit.text;
        at = edit.end;
    }
    text += glb.json.substr(at);
    while (text.size() % 4 != 0) {
        text.push_back(' ');
    }

    const std::size_t size = k_header_size + k_chunk_header_size + text.size() +
                             k_chunk_header_size + binary.size() + glb.rest.size();
    if (size > std::numeric_limits<std::uint32_t>::max()) {
        return image_error("The model is larger than a .glb file can be");
    }
    std::vector<std::byte> out;
    out.reserve(size);
    append_u32(out, k_glb_magic);
    append_u32(out, 2);
    append_u32(out, size);
    append_u32(out, text.size());
    append_u32(out, k_json_chunk);
    const auto text_bytes = std::as_bytes(std::span(text));
    out.insert(out.end(), text_bytes.begin(), text_bytes.end());
    append_u32(out, binary.size());
    append_u32(out, k_binary_chunk);
    out.insert(out.end(), binary.begin(), binary.end());
    out.insert(out.end(), glb.rest.begin(), glb.rest.end());
    return out;
}

} // namespace dream::runtime
