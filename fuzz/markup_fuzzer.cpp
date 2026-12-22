// Interfaces: a document and its style sheet, read, laid out, drawn and typed into.
#include "fuzz.h"

#include "markup/markup.h"

#include <fstream>
#include <iterator>
#include <optional>

namespace {

std::vector<std::byte> read_font() {
    std::ifstream file(DREAM_FUZZ_FONT, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    const auto bytes = std::as_bytes(std::span(text.data(), text.size()));
    return {bytes.begin(), bytes.end()};
}

class Host final : public markup::Host {
public:
    std::vector<std::byte> document;
    std::vector<std::byte> style;

    std::optional<std::vector<std::byte>> read_file(std::string_view path) override {
        static const std::vector<std::byte> font = read_font();
        return path.ends_with(".ttf") ? font : path.ends_with(".rml") ? document : style;
    }
    std::optional<markup::TextureId> create_texture(std::uint32_t /*width*/,
                                                    std::uint32_t /*height*/,
                                                    std::span<const std::byte> /*rgba*/,
                                                    bool /*coverage*/) override {
        return markup::TextureId{1};
    }
    std::optional<markup::Image> load_image(std::string_view /*path*/) override {
        return markup::Image{.texture = 1, .width = 16, .height = 16};
    }
    void release_texture(markup::TextureId /*texture*/) override {}
};

} // namespace

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // The style sheet, if any, follows the document's end.
    const std::string_view text = dream::fuzz::as_text(std::as_bytes(std::span(data, size)));
    constexpr std::string_view k_end = "</rml>";
    const std::size_t end = text.find(k_end);
    const std::size_t split = end == std::string_view::npos ? size : end + k_end.size();
    const auto bytes = std::as_bytes(std::span(data, size));

    // One for the whole run, since reading the font takes longer than all the rest: each document
    // is closed at the end.
    static Host host;
    static markup::Context context(host);
    static const bool has_font = context.load_font("font.ttf");
    if (!has_font) {
        std::abort();
    }
    host.document.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(split));
    host.style.assign(bytes.begin() + static_cast<std::ptrdiff_t>(split), bytes.end());
    const std::optional<markup::DocumentId> document = context.load_document("ui.rml");
    if (!document.has_value()) {
        return 0;
    }
    context.show(*document);
    context.update(640.0f, 360.0f, 0.016f, 1.0f);
    static_cast<void>(context.render());
    context.pointer_moved(320.0f, 180.0f);
    context.pointer_button(markup::Button::Left, true);
    context.pointer_button(markup::Button::Left, false);
    context.key(markup::Key::Tab, true);
    context.text("a\xC3\xB1");
    context.key(markup::Key::Backspace, true);
    context.wheel(0.0f, 1.0f);
    context.update(640.0f, 360.0f, 0.016f, 2.0f);
    static_cast<void>(context.render());
    context.close(*document);
    return 0;
}
