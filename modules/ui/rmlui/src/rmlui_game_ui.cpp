#include "dream/core/clock.h"
#include "dream/core/handle.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/ui/game_ui.h"
#include "shapes.h"
#include "text_order.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Elements/ElementFormControlTextArea.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dream::modules {
namespace {

using namespace ui;

Rml::Input::KeyIdentifier to_rml(platform::Key key) {
    using platform::Key;
    using namespace Rml::Input;
    if (key >= Key::A && key <= Key::Z) {
        return static_cast<KeyIdentifier>(KI_A + (static_cast<int>(key) - static_cast<int>(Key::A)));
    }
    if (key >= Key::Digit0 && key <= Key::Digit9) {
        return static_cast<KeyIdentifier>(KI_0 +
                                          (static_cast<int>(key) - static_cast<int>(Key::Digit0)));
    }
    if (key >= Key::F1 && key <= Key::F12) {
        return static_cast<KeyIdentifier>(KI_F1 +
                                          (static_cast<int>(key) - static_cast<int>(Key::F1)));
    }
    switch (key) {
    case Key::Space:
        return KI_SPACE;
    case Key::Enter:
        return KI_RETURN;
    case Key::Escape:
        return KI_ESCAPE;
    case Key::Tab:
        return KI_TAB;
    case Key::Backspace:
        return KI_BACK;
    case Key::Delete:
        return KI_DELETE;
    case Key::Home:
        return KI_HOME;
    case Key::End:
        return KI_END;
    case Key::Left:
        return KI_LEFT;
    case Key::Right:
        return KI_RIGHT;
    case Key::Up:
        return KI_UP;
    case Key::Down:
        return KI_DOWN;
    case Key::LeftShift:
        return KI_LSHIFT;
    case Key::RightShift:
        return KI_RSHIFT;
    case Key::LeftControl:
        return KI_LCONTROL;
    case Key::RightControl:
        return KI_RCONTROL;
    case Key::LeftAlt:
        return KI_LMENU;
    case Key::RightAlt:
        return KI_RMENU;
    default:
        return KI_UNKNOWN;
    }
}

// RmlUi talks to the engine through three global interfaces. They forward to the one GameUi alive.
class Bridge final : public Rml::SystemInterface, public Rml::FileInterface,
                     public Rml::RenderInterface {
public:
    explicit Bridge(Host& host) : m_host(host) {}

    // --- System ---

    double GetElapsedTime() override {
        return m_clock.elapsed_seconds();
    }

    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override {
        switch (type) {
        case Rml::Log::LT_ERROR:
        case Rml::Log::LT_ASSERT:
            DREAM_LOG_ERROR("RmlUi: {}", message);
            break;
        case Rml::Log::LT_WARNING:
            DREAM_LOG_WARNING("RmlUi: {}", message);
            break;
        default:
            break;
        }
        return true;
    }

    // Paths are virtual paths such as "assets:/ui/menu.rml". Relative paths are relative to the
    // document's folder.
    void JoinPath(Rml::String& translated, const Rml::String& document_path,
                  const Rml::String& path) override {
        if (path.find(":/") != Rml::String::npos || document_path.empty()) {
            translated = path;
            return;
        }
        const std::size_t slash = document_path.find_last_of('/');
        const std::string joined =
            (slash == Rml::String::npos ? std::string() : document_path.substr(0, slash + 1)) + path;

        // Resolves "." and ".." after the "assets:/" part, which the file system doesn't accept.
        const std::size_t root = joined.find(":/");
        const std::size_t start = root == std::string::npos ? 0 : root + 2;
        std::vector<std::string> parts;
        std::size_t begin = start;
        while (begin <= joined.size()) {
            const std::size_t end = std::min(joined.find('/', begin), joined.size());
            const std::string part = joined.substr(begin, end - begin);
            if (part == "..") {
                if (!parts.empty()) {
                    parts.pop_back();
                }
            } else if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
            begin = end + 1;
        }
        translated = joined.substr(0, start);
        for (std::size_t i = 0; i < parts.size(); ++i) {
            translated += (i == 0 ? "" : "/") + parts[i];
        }
    }

    // --- Files ---

    struct OpenFile {
        std::vector<std::byte> data;
        std::size_t position = 0;
    };

    Rml::FileHandle Open(const Rml::String& path) override {
        core::Result<std::vector<std::byte>> data = m_host.read_file(path);
        if (!data.has_value()) {
            return 0;
        }
        auto* const file = new OpenFile{std::move(data).value(), 0};
        return reinterpret_cast<Rml::FileHandle>(file);
    }

    void Close(Rml::FileHandle handle) override {
        delete reinterpret_cast<OpenFile*>(handle);
    }

    size_t Read(void* buffer, size_t size, Rml::FileHandle handle) override {
        auto* const file = reinterpret_cast<OpenFile*>(handle);
        const std::size_t count = std::min(size, file->data.size() - file->position);
        std::memcpy(buffer, file->data.data() + file->position, count);
        file->position += count;
        return count;
    }

    bool Seek(Rml::FileHandle handle, long offset, int origin) override {
        auto* const file = reinterpret_cast<OpenFile*>(handle);
        const auto base = static_cast<long long>(origin == SEEK_SET   ? 0
                                                 : origin == SEEK_CUR ? file->position
                                                                      : file->data.size());
        const long long target = base + offset;
        if (target < 0 || target > static_cast<long long>(file->data.size())) {
            return false;
        }
        file->position = static_cast<std::size_t>(target);
        return true;
    }

    size_t Tell(Rml::FileHandle handle) override {
        return reinterpret_cast<OpenFile*>(handle)->position;
    }

    size_t Length(Rml::FileHandle handle) override {
        return reinterpret_cast<OpenFile*>(handle)->data.size();
    }

    // --- Rendering, which records triangles into the draw list ---

    struct Geometry {
        std::vector<Rml::Vertex> vertices;
        std::vector<int> indices;
    };

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                Rml::Span<const int> indices) override {
        auto* const geometry = new Geometry{
            std::vector<Rml::Vertex>(vertices.begin(), vertices.end()),
            std::vector<int>(indices.begin(), indices.end()),
        };
        return reinterpret_cast<Rml::CompiledGeometryHandle>(geometry);
    }

    void RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation,
                        Rml::TextureHandle texture) override {
        const auto* const geometry = reinterpret_cast<const Geometry*>(handle);
        if (const auto picture = m_pictures.find(texture); picture != m_pictures.end()) {
            draw_picture(picture->second, *geometry, translation);
            return;
        }
        Piece piece{.texture = static_cast<TextureId>(texture),
                    .clip = clip(),
                    .outside = m_mask_enabled ? m_outside : std::vector<core::Vec2>{}};
        // Transformed here, translation first, as the draw list has no matrices. What isn't keeps
        // its vertices, and the command moves them.
        const bool moved = m_transform.has_value() || !m_layers.empty();
        piece.shape.vertices.reserve(geometry->vertices.size());
        for (const Rml::Vertex& vertex : geometry->vertices) {
            const core::Vec2 position{vertex.position.x, vertex.position.y};
            piece.shape.vertices.push_back(Vertex{
                .position = moved ? transformed(position, translation) : position,
                .uv = core::Vec2{vertex.tex_coord.x, vertex.tex_coord.y},
                .color = packed(vertex.colour),
            });
        }
        piece.shape.indices.assign(geometry->indices.begin(), geometry->indices.end());
        if (!moved) {
            piece.translation = core::Vec2{translation.x, translation.y};
        }
        add(std::move(piece));
    }

    // --- Layers, which RmlUi draws an element's shadow in (ADR 0148) ---
    //
    // The renderer draws triangles into the window alone, so a layer keeps what is drawn into it,
    // and drawing the layer draws all that again, where it belongs.

    Rml::LayerHandle PushLayer() override {
        m_layers.emplace_back();
        return static_cast<Rml::LayerHandle>(m_layers.size());
    }

    void PopLayer() override {
        m_layers.pop_back();
    }

    // Of the filters, only the blur of a shadow does anything; others leave the layer as it is.
    void CompositeLayers(Rml::LayerHandle source, Rml::LayerHandle destination,
                         Rml::BlendMode /*blend_mode*/,
                         Rml::Span<const Rml::CompiledFilterHandle> filters) override {
        // The window can't be read back, as for blurring what is behind an element.
        if (source == 0 || source > m_layers.size() || source == destination) {
            return;
        }
        std::vector<Piece> pieces = std::move(m_layers[source - 1]);
        m_layers[source - 1].clear();
        for (Piece& piece : pieces) {
            // An outer shadow is a box, drawn only outside the element's. An inner one is what
            // is left of the element's around a smaller box, and keeps its hard edge.
            const bool outer =
                destination != 0 && m_mask_enabled && !m_outside.empty() && piece.texture == 0;
            if (outer && !filters.empty()) {
                // The filter's handle is its sigma, half of the shadow's blur radius.
                piece.shape = softened_box(
                    piece.shape,
                    2.0f * std::bit_cast<float>(static_cast<std::uint32_t>(filters[0])));
            }
            add(std::move(piece), destination);
        }
    }

    // What the layer holds, kept to be drawn wherever RmlUi draws the texture.
    Rml::TextureHandle SaveLayerAsTexture() override {
        if (m_layers.empty()) {
            return 0;
        }
        Picture picture{.pieces = m_layers.back()};
        // Cut once here rather than each time it is drawn.
        for (Piece& piece : picture.pieces) {
            if (!piece.outside.empty()) {
                piece.shape = outside_of(piece.shape, piece.outside);
                piece.outside.clear();
            }
        }
        // Far from the host's own textures, which count from 1.
        const Rml::TextureHandle handle = k_first_picture + m_next_picture++;
        m_pictures.emplace(handle, std::move(picture));
        return handle;
    }

    Rml::CompiledFilterHandle CompileFilter(const Rml::String& name,
                                            const Rml::Dictionary& parameters) override {
        const float sigma = name == "blur" ? Rml::Get(parameters, "sigma", 0.0f) : 0.0f;
        return sigma > 0.0f ? std::bit_cast<std::uint32_t>(sigma) : 0;
    }

    void ReleaseFilter(Rml::CompiledFilterHandle /*filter*/) override {}

    // Elements' transforms, such as a menu moved back by half its size to center it. Nothing
    // means none.
    void SetTransform(const Rml::Matrix4f* transform) override {
        m_transform =
            transform != nullptr ? std::optional<Rml::Matrix4f>(*transform) : std::nullopt;
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override {
        delete reinterpret_cast<Geometry*>(handle);
    }

    Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) override {
        const core::Result<LoadedTexture> loaded = m_host.load_texture(source, true);
        if (!loaded.has_value()) {
            DREAM_LOG_WARNING("RmlUi: {}", loaded.error().message);
            return 0;
        }
        dimensions = Rml::Vector2i(static_cast<int>(loaded.value().width),
                                   static_cast<int>(loaded.value().height));
        return static_cast<Rml::TextureHandle>(loaded.value().id);
    }

    // RmlUi makes these for font glyphs and other generated images, already premultiplied.
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source,
                                       Rml::Vector2i dimensions) override {
        const core::Result<TextureId> created = m_host.create_texture(
            static_cast<std::uint32_t>(dimensions.x), static_cast<std::uint32_t>(dimensions.y),
            std::as_bytes(std::span(source.data(), source.size())), TextureKind::Coverage);
        return created.has_value() ? static_cast<Rml::TextureHandle>(created.value()) : 0;
    }

    void ReleaseTexture(Rml::TextureHandle texture) override {
        if (m_pictures.erase(texture) > 0) {
            return;
        }
        m_host.release_texture(static_cast<TextureId>(texture));
    }

    void EnableScissorRegion(bool enable) override {
        m_scissor_enabled = enable;
    }

    void SetScissorRegion(Rml::Rectanglei region) override {
        m_scissor = ClipRect{region.Left(), region.Top(), region.Width(), region.Height()};
    }

    // RmlUi clips what a transformed element scrolls with a mask rather than a scissor. Here the
    // mask is the rectangle around its shape, exact for the translations menus center with.
    void EnableClipMask(bool enable) override {
        m_mask_enabled = enable;
    }

    void RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle handle,
                          Rml::Vector2f translation) override {
        const auto* const geometry = reinterpret_cast<const Geometry*>(handle);
        if (operation != Rml::ClipMaskOperation::Intersect) {
            m_outside.clear();
        }
        // What is outside a shape isn't a rectangle; only box shadows ask for it, and what they
        // draw is cut to it.
        if (operation == Rml::ClipMaskOperation::SetInverse || geometry->vertices.empty()) {
            std::vector<Vertex> corners;
            for (const Rml::Vertex& vertex : geometry->vertices) {
                corners.push_back(
                    Vertex{.position = transformed(core::Vec2{vertex.position.x, vertex.position.y},
                                                   translation),
                           .uv = {}});
            }
            m_outside = outline_of(corners);
            m_mask.reset();
            return;
        }
        core::Vec2 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
        core::Vec2 high{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
        for (const Rml::Vertex& vertex : geometry->vertices) {
            const core::Vec2 position =
                transformed(core::Vec2{vertex.position.x, vertex.position.y}, translation);
            low = core::Vec2{std::min(low.x, position.x), std::min(low.y, position.y)};
            high = core::Vec2{std::max(high.x, position.x), std::max(high.y, position.y)};
        }
        const auto left = static_cast<std::int32_t>(std::round(low.x));
        const auto top = static_cast<std::int32_t>(std::round(low.y));
        const ClipRect shape{left, top, static_cast<std::int32_t>(std::round(high.x)) - left,
                             static_cast<std::int32_t>(std::round(high.y)) - top};
        m_mask = operation == Rml::ClipMaskOperation::Intersect && m_mask.has_value()
                     ? intersection(*m_mask, shape)
                     : shape;
    }

    DrawList& list() noexcept {
        return m_list;
    }

private:
    // One draw, with its vertices where they go, but for the translation.
    struct Piece {
        Shape shape{};
        TextureId texture = 0;
        std::optional<ClipRect> clip{};
        core::Vec2 translation{};
        // Drawn only outside this outline, if there is one.
        std::vector<core::Vec2> outside{};
    };

    // A layer kept as a texture: what was drawn into it, in pixels from its top left.
    struct Picture {
        std::vector<Piece> pieces;
    };

    static constexpr Rml::TextureHandle k_first_picture = Rml::TextureHandle{1} << 30;

    [[nodiscard]] static std::uint32_t packed(const Rml::ColourbPremultiplied& c) {
        return std::uint32_t{c.red} | (std::uint32_t{c.green} << 8) |
               (std::uint32_t{c.blue} << 16) | (std::uint32_t{c.alpha} << 24);
    }

    void add(Piece piece) {
        add(std::move(piece), m_layers.size());
    }

    // Into a layer, or the draw list for 0.
    void add(Piece piece, std::size_t layer) {
        if (layer > 0) {
            m_layers[layer - 1].push_back(std::move(piece));
            return;
        }
        if (!piece.outside.empty()) {
            piece.shape = outside_of(piece.shape, piece.outside);
        }
        const auto base = static_cast<std::uint32_t>(m_list.vertices.size());
        const auto first = static_cast<std::uint32_t>(m_list.indices.size());
        m_list.vertices.insert(m_list.vertices.end(), piece.shape.vertices.begin(),
                               piece.shape.vertices.end());
        for (const std::uint32_t index : piece.shape.indices) {
            m_list.indices.push_back(base + index);
        }
        m_list.commands.push_back(DrawCommand{
            .first_index = first,
            .index_count = static_cast<std::uint32_t>(piece.shape.indices.size()),
            .texture = piece.texture,
            .clip = piece.clip,
            .translation = piece.translation,
        });
    }

    // Draws a picture where a rectangle with it as its texture goes. RmlUi draws a shadow's at its
    // own size, so its pixels only move: the scissor it was made with isn't its size, as RmlUi cuts
    // that to the window, which a large box's shadow goes past.
    void draw_picture(const Picture& picture, const Geometry& rectangle,
                      Rml::Vector2f translation) {
        if (rectangle.vertices.empty()) {
            return;
        }
        const Rml::Vertex* low = &rectangle.vertices.front();
        for (const Rml::Vertex& vertex : rectangle.vertices) {
            if (vertex.tex_coord.x + vertex.tex_coord.y < low->tex_coord.x + low->tex_coord.y) {
                low = &vertex;
            }
        }
        const core::Vec2 top_left{low->position.x, low->position.y};
        const std::uint32_t tint = packed(low->colour);
        for (const Piece& kept : picture.pieces) {
            Piece piece = kept;
            for (Vertex& vertex : piece.shape.vertices) {
                vertex.position =
                    transformed(top_left + vertex.position + piece.translation, translation);
                vertex.color = multiplied(vertex.color, tint);
            }
            piece.translation = {};
            piece.clip = clip();
            piece.outside = m_mask_enabled ? m_outside : std::vector<core::Vec2>{};
            add(std::move(piece));
        }
    }

    [[nodiscard]] static std::uint32_t multiplied(std::uint32_t a, std::uint32_t b) {
        std::uint32_t result = 0;
        for (std::uint32_t shift = 0; shift < 32; shift += 8) {
            result |= (((a >> shift) & 0xffu) * ((b >> shift) & 0xffu) + 127u) / 255u << shift;
        }
        return result;
    }

    [[nodiscard]] core::Vec2 transformed(core::Vec2 position, Rml::Vector2f translation) const {
        position = core::Vec2{position.x + translation.x, position.y + translation.y};
        if (!m_transform.has_value()) {
            return position;
        }
        const Rml::Vector4f moved =
            *m_transform * Rml::Vector4f(position.x, position.y, 0.0f, 1.0f);
        const float w = moved.w != 0.0f ? moved.w : 1.0f;
        return core::Vec2{moved.x / w, moved.y / w};
    }

    [[nodiscard]] static ClipRect intersection(const ClipRect& a, const ClipRect& b) {
        const std::int32_t left = std::max(a.x, b.x);
        const std::int32_t top = std::max(a.y, b.y);
        return ClipRect{left, top, std::max(std::min(a.x + a.width, b.x + b.width) - left, 0),
                        std::max(std::min(a.y + a.height, b.y + b.height) - top, 0)};
    }

    [[nodiscard]] std::optional<ClipRect> clip() const {
        const std::optional<ClipRect> mask = m_mask_enabled ? m_mask : std::nullopt;
        if (!m_scissor_enabled) {
            return mask;
        }
        return mask.has_value() ? intersection(m_scissor, *mask) : m_scissor;
    }

    Host& m_host;
    core::Stopwatch m_clock;
    DrawList m_list;
    ClipRect m_scissor;
    bool m_scissor_enabled = false;
    std::optional<ClipRect> m_mask;
    // Set instead of the mask, for what is drawn outside a shape.
    std::vector<core::Vec2> m_outside;
    bool m_mask_enabled = false;
    std::optional<Rml::Matrix4f> m_transform;
    std::vector<std::vector<Piece>> m_layers;
    std::unordered_map<Rml::TextureHandle, Picture> m_pictures;
    Rml::TextureHandle m_next_picture = 0;
};

struct Document {
    Rml::ElementDocument* element = nullptr;
};

// The pixels a field covers, as platforms take them.
platform::SurfaceRect field_area(float x, float y, float width, float height) {
    return platform::SurfaceRect{static_cast<std::int32_t>(x), static_cast<std::int32_t>(y),
                                 static_cast<std::uint32_t>(std::max(width, 0.0f)),
                                 static_cast<std::uint32_t>(std::max(height, 0.0f))};
}

platform::TextInput::Kind field_kind(bool password, std::string_view input_mode) {
    if (password) {
        return platform::TextInput::Kind::Password;
    }
    if (input_mode == "email") {
        return platform::TextInput::Kind::Email;
    }
    return input_mode == "numeric" ? platform::TextInput::Kind::Number
                                   : platform::TextInput::Kind::Text;
}

TextDirection direction_of(const Rml::TextShapingContext& context) noexcept {
    switch (context.text_direction) {
    case Rml::Style::Direction::Ltr:
        return TextDirection::LeftToRight;
    case Rml::Style::Direction::Rtl:
        return TextDirection::RightToLeft;
    case Rml::Style::Direction::Auto:
        break;
    }
    return TextDirection::Auto;
}

// RmlUi's own font engine, which draws a line's characters one after another from left to right,
// given each line in the order and with the letters it is shown with (ADR 0107). Widths are
// measured the same way, as joined letters are narrower.
class DirectedFontEngine final : public Rml::FontEngineInterface {
public:
    // Replaces RmlUi's once it has started. `base` is RmlUi's until it shuts down.
    explicit DirectedFontEngine(Rml::FontEngineInterface& base) : m_base(base) {}

    void Shutdown() override {
        m_base.Shutdown();
    }

    bool LoadFontFace(const Rml::String& file_name, int face_index, bool fallback_face,
                      Rml::Style::FontWeight weight) override {
        return m_base.LoadFontFace(file_name, face_index, fallback_face, weight);
    }

    bool LoadFontFace(const Rml::String& file_name, int face_index, const Rml::String& family,
                      Rml::Style::FontStyle style, Rml::Style::FontWeight weight,
                      bool fallback_face) override {
        return m_base.LoadFontFace(file_name, face_index, family, style, weight, fallback_face);
    }

    bool LoadFontFace(Rml::Span<const Rml::byte> data, int face_index, const Rml::String& family,
                      Rml::Style::FontStyle style, Rml::Style::FontWeight weight,
                      bool fallback_face) override {
        return m_base.LoadFontFace(data, face_index, family, style, weight, fallback_face);
    }

    Rml::FontFaceHandle GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
                                          Rml::Style::FontWeight weight, int size) override {
        return m_base.GetFontFaceHandle(family, style, weight, size);
    }

    Rml::FontEffectsHandle PrepareFontEffects(Rml::FontFaceHandle handle,
                                              const Rml::FontEffectList& effects) override {
        return m_base.PrepareFontEffects(handle, effects);
    }

    const Rml::FontMetrics& GetFontMetrics(Rml::FontFaceHandle handle) override {
        return m_base.GetFontMetrics(handle);
    }

    int GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView string,
                       const Rml::TextShapingContext& context,
                       Rml::Character prior_character) override {
        const std::string_view line(string.begin(), string.size());
        const TextDirection direction = direction_of(context);
        if (!needs_display_order(line, direction)) {
            return m_base.GetStringWidth(handle, string, context, prior_character);
        }
        return m_base.GetStringWidth(handle, display_order(line, direction), context,
                                     prior_character);
    }

    int GenerateString(Rml::RenderManager& render_manager, Rml::FontFaceHandle face_handle,
                       Rml::FontEffectsHandle effects, Rml::StringView string,
                       Rml::Vector2f position, Rml::ColourbPremultiplied colour, float opacity,
                       const Rml::TextShapingContext& context,
                       Rml::TexturedMeshList& mesh_list) override {
        const std::string_view line(string.begin(), string.size());
        const TextDirection direction = direction_of(context);
        if (!needs_display_order(line, direction)) {
            return m_base.GenerateString(render_manager, face_handle, effects, string, position,
                                         colour, opacity, context, mesh_list);
        }
        return m_base.GenerateString(render_manager, face_handle, effects,
                                     display_order(line, direction), position, colour, opacity,
                                     context, mesh_list);
    }

    int GetVersion(Rml::FontFaceHandle handle) override {
        return m_base.GetVersion(handle);
    }

    void ReleaseFontResources() override {
        m_base.ReleaseFontResources();
    }

private:
    Rml::FontEngineInterface& m_base;
};

// RmlUi's state is global, so one GameUi may exist at a time.
bool g_in_use = false;

class RmlUiGameUi final : public GameUi, private Rml::EventListener {
public:
    RmlUiGameUi() {
        g_in_use = true;
    }

    ~RmlUiGameUi() override {
        if (m_context != nullptr) {
            Rml::RemoveContext(m_context->GetName());
        }
        if (m_initialised) {
            Rml::Shutdown();
        }
        g_in_use = false;
    }

    RmlUiGameUi(const RmlUiGameUi&) = delete;
    RmlUiGameUi& operator=(const RmlUiGameUi&) = delete;

    core::Result<void> initialize(Host& host) override {
        if (m_bridge != nullptr) {
            return core::Error{core::ErrorCode::InvalidArgument, "Already initialized"};
        }
        m_bridge = std::make_unique<Bridge>(host);
        Rml::SetSystemInterface(m_bridge.get());
        Rml::SetFileInterface(m_bridge.get());
        Rml::SetRenderInterface(m_bridge.get());
        if (!Rml::Initialise()) {
            return core::Error{core::ErrorCode::Unknown, "RmlUi could not start"};
        }
        m_initialised = true;
        m_font_engine = std::make_unique<DirectedFontEngine>(*Rml::GetFontEngineInterface());
        Rml::SetFontEngineInterface(m_font_engine.get());
        m_context = Rml::CreateContext("main", Rml::Vector2i(1, 1));
        if (m_context == nullptr) {
            return core::Error{core::ErrorCode::Unknown, "RmlUi could not create a context"};
        }
        return {};
    }

    core::Result<void> load_font(std::string_view path) override {
        if (!Rml::LoadFontFace(std::string(path), !m_has_font)) {
            return core::Error{core::ErrorCode::NotFound,
                               std::string("Could not load the font ") + std::string(path)};
        }
        m_has_font = true;
        return {};
    }

    // RmlUi gives a character the fonts of the family the style sheet names lack from its
    // fallback faces, so a language's font needs no style sheet of its own (ADR 0100).
    core::Result<void> load_fallback_font(std::string_view path) override {
        if (!Rml::LoadFontFace(std::string(path), true)) {
            return core::Error{core::ErrorCode::NotFound,
                               std::string("Could not load the font ") + std::string(path)};
        }
        m_has_font = true;
        return {};
    }

    void set_translator(std::function<std::string(std::string_view key)> translate) override {
        m_translate = std::move(translate);
    }

    void translate_documents() override {
        if (!m_translate) {
            return;
        }
        for (const auto& [element, handle] : m_by_element) {
            translate(*element);
        }
        m_search_focus = true;
    }

    void set_right_to_left(bool right_to_left) override {
        m_right_to_left = right_to_left;
        for (const auto& [element, handle] : m_by_element) {
            direct(*element);
        }
    }

    core::Result<DocumentHandle> load_document(std::string_view path) override {
        Rml::ElementDocument* const element = m_context->LoadDocument(std::string(path));
        if (element == nullptr) {
            return core::Error{core::ErrorCode::NotFound,
                               std::string("Could not load the document ") + std::string(path)};
        }
        if (m_translate) {
            translate(*element);
        }
        direct(*element);
        prepare_navigation(*element);
        scale_text(*element);
        const auto handle = m_documents.create(Document{element});
        element->AddEventListener(Rml::EventId::Click, this);
        element->AddEventListener(Rml::EventId::Change, this);
        element->AddEventListener(Rml::EventId::Submit, this);
        m_by_element[element] = handle_cast<DocumentTag>(handle);
        return handle_cast<DocumentTag>(handle);
    }

    void show(DocumentHandle document) override {
        if (Document* const found = find(document)) {
            if (m_placed.box && m_placed.box->GetOwnerDocument() == found->element) {
                release_box();
            }
            found->element->Show();
            m_search_focus = true;
        }
    }

    void hide(DocumentHandle document) override {
        if (Document* const found = find(document)) {
            m_scroller.reset();
            found->element->Hide();
            m_search_focus = true;
        }
    }

    void close(DocumentHandle document) override {
        if (Document* const found = find(document)) {
            m_scroller.reset();
            m_by_element.erase(found->element);
            m_entered.clear();
            found->element->RemoveEventListener(Rml::EventId::Click, this);
            found->element->RemoveEventListener(Rml::EventId::Change, this);
            found->element->RemoveEventListener(Rml::EventId::Submit, this);
            found->element->Close();
            m_documents.destroy(handle_cast<Document>(document));
            m_search_focus = true;
        }
    }

    bool is_visible(DocumentHandle document) const override {
        const Document* const found = m_documents.get(handle_cast<Document>(document));
        return found != nullptr && found->element->IsVisible();
    }

    core::Result<void> set_text(DocumentHandle document, std::string_view element_id,
                                std::string_view text) override {
        Rml::Element* const element = find_element(document, element_id);
        if (element == nullptr) {
            return missing(element_id);
        }
        element->SetInnerRML(Rml::StringUtilities::EncodeRml(std::string(text)));
        m_search_focus = true;
        return {};
    }

    core::Result<void> set_class(DocumentHandle document, std::string_view element_id,
                                 std::string_view name, bool enabled) override {
        Rml::Element* const element = find_element(document, element_id);
        if (element == nullptr) {
            return missing(element_id);
        }
        element->SetClass(std::string(name), enabled);
        m_search_focus = true;
        return {};
    }

    bool set_opacity(DocumentHandle document, std::string_view element_id, float opacity) override {
        Rml::Element* const element = find_element(document, element_id);
        return element != nullptr &&
               element->SetProperty(
                   Rml::PropertyId::Opacity,
                   Rml::Property(std::clamp(opacity, 0.0f, 1.0f), Rml::Unit::NUMBER));
    }

    std::optional<std::string> value(DocumentHandle document,
                                     std::string_view element_id) const override {
        Rml::Element* const element = find_element(document, element_id);
        if (element == nullptr) {
            return std::nullopt;
        }
        // A checkbox's value counts only while it is ticked, as its Change events give it.
        if (is_checkbox(*element)) {
            return element->HasAttribute("checked")
                       ? element->GetAttribute<Rml::String>("value", "on")
                       : Rml::String();
        }
        if (auto* const control = rmlui_dynamic_cast<Rml::ElementFormControl*>(element)) {
            return control->GetValue();
        }
        return element->GetAttribute<Rml::String>("value", "");
    }

    core::Result<void> set_value(DocumentHandle document, std::string_view element_id,
                                 std::string_view value) override {
        Rml::Element* const element = find_element(document, element_id);
        if (element == nullptr) {
            return missing(element_id);
        }
        // RmlUi announces the change, now or in the next update, as if the player made it.
        m_quiet_changes.push_back(element);
        if (is_checkbox(*element)) {
            // Any value ticks it, and none clears it.
            if (value.empty()) {
                element->RemoveAttribute("checked");
            } else {
                element->SetAttribute("checked", "");
            }
        } else if (auto* const control = rmlui_dynamic_cast<Rml::ElementFormControl*>(element)) {
            control->SetValue(std::string(value));
            std::erase(m_entered, element);
        } else {
            element->SetAttribute("value", std::string(value));
        }
        return {};
    }

    bool handle_event(const platform::Event& event) override {
        if (m_context == nullptr) {
            return false;
        }
        return std::visit(
            [&](const auto& value) -> bool {
                using Type = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<Type, platform::PointerMoved>) {
                    m_pointer_x = value.x;
                    if (drag_scroll(value.y)) {
                        return true;
                    }
                    m_context->ProcessMouseMove(static_cast<int>(value.x),
                                                static_cast<int>(value.y), m_modifiers);
                    return wants_pointer();
                } else if constexpr (std::is_same_v<Type, platform::PointerButtonChanged>) {
                    const int button = value.button == platform::PointerButton::Right    ? 1
                                       : value.button == platform::PointerButton::Middle ? 2
                                                                                         : 0;
                    const bool was_scrolling = m_scrolling;
                    if (button == 0) {
                        Rml::Element* const scroller =
                            value.pressed ? scroller_at(m_context->GetHoverElement()) : nullptr;
                        m_scroller = scroller != nullptr ? scroller->GetObserverPtr()
                                                         : Rml::ObserverPtr<Rml::Element>{};
                        m_drag_start = m_pointer_y;
                        m_scrolling = false;
                    }
                    if (value.pressed) {
                        m_context->ProcessMouseButtonDown(button, m_modifiers);
                    } else {
                        m_context->ProcessMouseButtonUp(button, m_modifiers);
                    }
                    return was_scrolling || wants_pointer();
                } else if constexpr (std::is_same_v<Type, platform::PointerWheel>) {
                    // RmlUi scrolls down for positive values.
                    m_context->ProcessMouseWheel(Rml::Vector2f(value.x, -value.y), m_modifiers);
                    return wants_pointer();
                } else if constexpr (std::is_same_v<Type, platform::KeyChanged>) {
                    update_modifiers(value);
                    const Rml::Input::KeyIdentifier key = to_rml(value.key);
                    if (key == Rml::Input::KI_UNKNOWN) {
                        return false;
                    }
                    // An arrow key with nothing focused focuses a menu's first element, as a
                    // gamepad's d-pad does.
                    const bool arrow = key == Rml::Input::KI_UP || key == Rml::Input::KI_DOWN ||
                                       key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT;
                    if (arrow && value.pressed && focused() == nullptr) {
                        m_arrow_focused = focus_first();
                        return m_arrow_focused;
                    }
                    if (arrow && !value.pressed && m_arrow_focused) {
                        m_arrow_focused = false;
                        return true;
                    }
                    return value.pressed ? !m_context->ProcessKeyDown(key, m_modifiers)
                                         : !m_context->ProcessKeyUp(key, m_modifiers);
                } else if constexpr (std::is_same_v<Type, platform::TextEntered>) {
                    return !m_context->ProcessTextInput(value.text);
                } else {
                    return false;
                }
            },
            event);
    }

    bool navigate(Navigation step) override {
        if (m_context == nullptr) {
            return false;
        }
        Rml::Element* const focus = focused();
        if (focus == nullptr) {
            return focus_first();
        }
        Rml::Input::KeyIdentifier key = Rml::Input::KI_RETURN;
        switch (step) {
        case Navigation::Up:
            key = Rml::Input::KI_UP;
            break;
        case Navigation::Down:
            key = Rml::Input::KI_DOWN;
            break;
        case Navigation::Left:
            key = Rml::Input::KI_LEFT;
            break;
        case Navigation::Right:
            key = Rml::Input::KI_RIGHT;
            break;
        case Navigation::Accept:
            break;
        }
        // The arrow keys RmlUi steps through documents with, as their own default action. A text
        // field keeps arrows for its caret, so its document gets them, which steps from the field.
        Rml::Element* target = focus;
        if (step != Navigation::Accept && is_text_field(*focus)) {
            target = focus->GetOwnerDocument();
        }
        Rml::Dictionary parameters;
        parameters["key_identifier"] = static_cast<int>(key);
        for (const char* const modifier : {"ctrl_key", "shift_key", "alt_key", "meta_key",
                                           "caps_lock_key", "num_lock_key", "scroll_lock_key"}) {
            parameters[modifier] = false;
        }
        const bool propagated = target->DispatchEvent(Rml::EventId::Keydown, parameters);
        target->DispatchEvent(Rml::EventId::Keyup, parameters);
        Rml::Element* const now = m_context->GetFocusElement();
        if (now != nullptr && now != focus) {
            now->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
            enter_field(*now);
        }
        return !propagated || now != focus;
    }

    bool focus_first() override {
        if (m_context == nullptr) {
            return false;
        }
        if (focused() != nullptr) {
            return true;
        }
        // Searched again only once documents or their contents change.
        if (!m_search_focus) {
            return false;
        }
        m_search_focus = false;
        // Documents later among the context's are drawn over earlier ones.
        for (int index = m_context->GetNumDocuments() - 1; index >= 0; --index) {
            Rml::ElementDocument* const document = m_context->GetDocument(index);
            if (document == nullptr || !document->IsVisible() || !m_by_element.contains(document)) {
                continue;
            }
            Rml::Element* first = document->FindNextTabElement(document, true, false);
            if (first == nullptr || first == document) {
                continue;
            }
            // One marked autofocus comes first.
            for (Rml::Element* element = first; element != nullptr && element != document;
                 element = document->FindNextTabElement(element, true, false)) {
                if (element->HasAttribute("autofocus")) {
                    first = element;
                    break;
                }
            }
            if (first->Focus(true)) {
                enter_field(*first);
                m_search_focus = true;
                return true;
            }
        }
        return false;
    }

    void set_text_scale(float scale) override {
        m_text_scale = scale;
        for (const auto& [element, handle] : m_by_element) {
            scale_text(*element);
        }
    }

    bool hold_in_place(DocumentHandle document, std::string_view element_id) override {
        Rml::Element* const element = find_element(document, element_id);
        if (element == nullptr || !element->IsVisible(true) || scrolling_box(*element) == nullptr) {
            return false;
        }
        // Rendering brings the transforms up to date.
        m_context->Render();
        const Rml::Vector2f corner = on_screen(*element, 0.0f);
        const Rml::Vector2f end = on_screen(*element, 1.0f);
        const bool pointed = m_pointer_x >= corner.x && m_pointer_x <= end.x &&
                             m_pointer_y >= corner.y && m_pointer_y <= end.y && end.y > corner.y;
        m_held.element = element->GetObserverPtr();
        m_held.y = pointed ? m_pointer_y : (corner.y + end.y) * 0.5f;
        m_held.fraction = pointed ? (m_pointer_y - corner.y) / (end.y - corner.y) : 0.5f;
        return true;
    }

    void update(const FrameInfo& frame) override {
        m_events.swap(m_pending);
        m_pending.clear();
        if (m_context == nullptr) {
            return;
        }
        m_margins = frame.margins;
        const Rml::Vector2i size(static_cast<int>(frame.size.width),
                                 static_cast<int>(frame.size.height));
        // Placed again from where the style sheet puts it, or left there in an interface of
        // another size, as after turning a phone.
        if (m_held.element || size != m_context->GetDimensions()) {
            release_box();
        }
        m_context->SetDimensions(size);
        m_display_scale = std::clamp(frame.display_scale, 0.5f, 6.0f);
        m_context->SetDensityIndependentPixelRatio(m_display_scale);
        m_context->Update();
        if (m_held.element) {
            place_held();
            m_held = {};
        }
        m_quiet_changes.clear();
    }

    std::span<const UiEvent> events() const override {
        return m_events;
    }

    // Over an element inside a document, rather than a document's own background, which often
    // fills the screen.
    bool wants_pointer() const override {
        if (m_context == nullptr) {
            return false;
        }
        const Rml::Element* const hover = m_context->GetHoverElement();
        return hover != nullptr && hover != hover->GetOwnerDocument() &&
               hover->GetOwnerDocument() != nullptr;
    }

    bool wants_text() const override {
        if (m_context == nullptr) {
            return false;
        }
        Rml::Element* const focus = m_context->GetFocusElement();
        if (focus == nullptr) {
            return false;
        }
        return is_text_field(*focus);
    }

    std::optional<TextField> text_field() const override {
        if (!wants_text()) {
            return std::nullopt;
        }
        Rml::Element* const focus = m_context->GetFocusElement();
        const auto document = m_by_element.find(focus->GetOwnerDocument());
        if (document == m_by_element.end() || !focus->IsVisible(true)) {
            return std::nullopt;
        }
        TextField result{.document = document->second, .element_id = focus->GetId()};
        result.input.kind = field_kind(focus->GetAttribute<Rml::String>("type", "") == "password",
                                       focus->GetAttribute<Rml::String>("inputmode", ""));
        result.input.multiline = focus->GetTagName() == "textarea";
        const Rml::Vector2f corner = focus->GetAbsoluteOffset(Rml::BoxArea::Border);
        const Rml::Vector2f size = focus->GetBox().GetSize(Rml::BoxArea::Border);
        result.input.area = field_area(corner.x, corner.y, size.x, size.y);
        result.input.field = reinterpret_cast<std::uintptr_t>(focus);
        return result;
    }

    bool focus(DocumentHandle document, std::string_view element_id) override {
        Rml::Element* const element = find_element(document, element_id);
        if (element == nullptr || !element->IsVisible(true)) {
            return false;
        }
        if (m_context->GetFocusElement() == element) {
            // The caret is where a press put it.
            if (std::ranges::find(m_entered, element) == m_entered.end()) {
                m_entered.push_back(element);
            }
            return true;
        }
        if (!element->Focus(true)) {
            return false;
        }
        enter_field(*element);
        return true;
    }

    void clear_focus() override {
        if (m_context == nullptr) {
            return;
        }
        if (Rml::Element* const focus = m_context->GetFocusElement()) {
            focus->Blur();
        }
    }

    const DrawList& render() override {
        DrawList& list = m_bridge->list();
        list.clear();
        list.premultiplied_alpha = true;
        if (m_context != nullptr) {
            add_margin_backgrounds(list);
            m_context->Render();
        }
        return list;
    }

    // A visible document's own background, such as a menu dimming the game, also covers the
    // margins around the safe area, where nothing else is laid out (ADR 0089). Drawn first, as
    // four bands around the area, so the document's own drawing inside it isn't covered twice.
    void add_margin_backgrounds(DrawList& list) const {
        const Margins& m = m_margins;
        if (m.left <= 0.0f && m.top <= 0.0f && m.right <= 0.0f && m.bottom <= 0.0f) {
            return;
        }
        const Rml::Vector2f size(m_context->GetDimensions());
        const float x0 = -m.left;
        const float y0 = -m.top;
        const float x1 = size.x + m.right;
        const float y1 = size.y + m.bottom;
        // Left, right, then top and bottom across the whole width.
        const std::array<std::array<float, 4>, 4> bands{{
            {x0, 0.0f, 0.0f, size.y},
            {size.x, 0.0f, x1, size.y},
            {x0, y0, x1, 0.0f},
            {x0, size.y, x1, y1},
        }};
        for (int i = 0; i < m_context->GetNumDocuments(); ++i) {
            Rml::ElementDocument* const document = m_context->GetDocument(i);
            if (document == nullptr || !document->IsVisible()) {
                continue;
            }
            const Rml::ComputedValues& values = document->GetComputedValues();
            const Rml::ColourbPremultiplied c =
                values.background_color().ToPremultiplied(values.opacity());
            if (c.alpha == 0) {
                continue;
            }
            const std::uint32_t color = std::uint32_t{c.red} | (std::uint32_t{c.green} << 8) |
                                        (std::uint32_t{c.blue} << 16) |
                                        (std::uint32_t{c.alpha} << 24);
            const auto first = static_cast<std::uint32_t>(list.indices.size());
            for (const std::array<float, 4>& band : bands) {
                if (band[2] <= band[0] || band[3] <= band[1]) {
                    continue;
                }
                const auto base = static_cast<std::uint32_t>(list.vertices.size());
                for (const core::Vec2 corner :
                     {core::Vec2{band[0], band[1]}, core::Vec2{band[2], band[1]},
                      core::Vec2{band[2], band[3]}, core::Vec2{band[0], band[3]}}) {
                    list.vertices.push_back(Vertex{.position = corner, .color = color});
                }
                for (const std::uint32_t index : {0U, 1U, 2U, 0U, 2U, 3U}) {
                    list.indices.push_back(base + index);
                }
            }
            const auto count = static_cast<std::uint32_t>(list.indices.size()) - first;
            if (count > 0) {
                list.commands.push_back(DrawCommand{.first_index = first, .index_count = count});
            }
        }
    }

private:
    // Rml::EventListener: turns clicks and changes into UiEvents, named after the nearest element
    // with an id.
    void ProcessEvent(Rml::Event& event) override {
        Rml::ElementDocument* const owner = event.GetCurrentElement()->GetOwnerDocument();
        const auto document = m_by_element.find(owner);
        if (document == m_by_element.end()) {
            return;
        }
        // Stops at the document, whose parent is RmlUi's root, named after the context.
        Rml::Element* element = event.GetTargetElement();
        while (element != nullptr && element != owner && element->GetId().empty()) {
            element = element->GetParentNode();
        }
        if (element == nullptr || element->GetId().empty()) {
            return;
        }

        UiEvent result{.document = document->second, .element_id = element->GetId()};
        switch (event.GetId()) {
        case Rml::EventId::Click:
            result.kind = UiEvent::Kind::Click;
            break;
        case Rml::EventId::Change:
            if (std::ranges::find(m_quiet_changes, event.GetTargetElement()) !=
                m_quiet_changes.end()) {
                return;
            }
            // Enter in a field of one line sends its form, or the field without one.
            if (event.GetParameter<bool>("linebreak", false)) {
                result.kind = UiEvent::Kind::Submit;
                for (Rml::Element* form = element; form != nullptr; form = form->GetParentNode()) {
                    if (form->GetTagName() == "form") {
                        result.element_id = form->GetId();
                        break;
                    }
                }
                break;
            }
            result.kind = UiEvent::Kind::Change;
            result.value = event.GetParameter<Rml::String>("value", "");
            break;
        case Rml::EventId::Submit:
            result.kind = UiEvent::Kind::Submit;
            break;
        default:
            return;
        }
        m_pending.push_back(std::move(result));
    }

    // Sets the document's own font size, from its style sheet's, for set_text_scale.
    void scale_text(Rml::ElementDocument& document) const {
        document.RemoveProperty(Rml::PropertyId::FontSize);
        const Rml::Property* const size = document.GetProperty(Rml::PropertyId::FontSize);
        if (m_text_scale != 1.0f && size != nullptr) {
            document.SetProperty(Rml::PropertyId::FontSize,
                                 Rml::Property(size->Get<float>() * m_text_scale, size->unit));
        }
    }

    // The element whose contents a drag from `element` scrolls: the nearest around it with more
    // than it shows. Null from sliders and scroll bars, whose drags are their own.
    static Rml::Element* scroller_at(Rml::Element* element) {
        for (; element != nullptr; element = element->GetParentNode()) {
            if (element->GetTagName() == "scrollbarvertical" ||
                (element->GetTagName() == "input" &&
                 element->GetAttribute<Rml::String>("type", "") == "range")) {
                return nullptr;
            }
            const Rml::Style::Overflow overflow = element->GetComputedValues().overflow_y();
            if ((overflow == Rml::Style::Overflow::Auto ||
                 overflow == Rml::Style::Overflow::Scroll) &&
                element->GetScrollHeight() > element->GetClientHeight() + 1.0f) {
                return element;
            }
        }
        return nullptr;
    }

    // The nearest box around `element` whose contents scroll once they don't fit.
    static Rml::Element* scrolling_box(Rml::Element& element) {
        for (Rml::Element* box = element.GetParentNode(); box != nullptr;
             box = box->GetParentNode()) {
            const Rml::Style::Overflow overflow = box->GetComputedValues().overflow_y();
            if (overflow == Rml::Style::Overflow::Auto ||
                overflow == Rml::Style::Overflow::Scroll) {
                return box;
            }
        }
        return nullptr;
    }

    // Where a point of an element's border box is, from its top left corner at 0 to its bottom
    // right one at 1, with the transforms as last rendered: any that move or scale it, but don't
    // turn it.
    static Rml::Vector2f on_screen(Rml::Element& element, float fraction) {
        const Rml::Vector2f point = element.GetAbsoluteOffset(Rml::BoxArea::Border) +
                                    element.GetBox().GetSize(Rml::BoxArea::Border) * fraction;
        // RmlUi only goes from the screen to the element, which is a line on each axis. Two points
        // give it, to go along it the other way.
        constexpr float k_apart = 1024.0f;
        Rml::Vector2f start(0.0f, 0.0f);
        Rml::Vector2f end(k_apart, k_apart);
        if (!element.Project(start) || !element.Project(end) || end.x == start.x ||
            end.y == start.y) {
            return point;
        }
        return (point - start) / (end - start) * k_apart;
    }

    // Lays out, and renders for the transforms, which may depend on the new sizes.
    void lay_out() {
        m_context->Update();
        m_context->Render();
    }

    // Puts the element of hold_in_place back where it was, after a layout.
    void place_held() {
        Rml::Element& element = *m_held.element.get();
        Rml::Element* const box = scrolling_box(element);
        if (box == nullptr || !element.IsVisible(true)) {
            return;
        }
        m_context->Render();
        const float screen = static_cast<float>(m_context->GetDimensions().y);
        const float element_height = element.GetBox().GetSize(Rml::BoxArea::Border).y;
        float top = on_screen(*box, 0.0f).y;
        float bottom = on_screen(*box, 1.0f).y;
        // The box keeps this far from the screen's edges, or as far as its style sheet has it.
        const float edge = std::max(std::min({8.0f * m_display_scale, top, screen - bottom}), 0.0f);

        // Where the element's top goes: wholly in view, still with the held point inside it.
        float wanted = m_held.y - m_held.fraction * element_height;
        const float first = m_held.y >= top ? top : edge;
        const float last = (m_held.y <= bottom ? bottom : screen - edge) - element_height;
        if (first <= last) {
            wanted = std::clamp(wanted, first, last);
        }
        // How far below that it is, once scrolled as far as that goes.
        const auto scroll = [&] {
            const float below = on_screen(element, 0.0f).y - wanted;
            box->SetScrollTop(box->GetScrollTop() + below);
            return on_screen(element, 0.0f).y - wanted;
        };
        const float left = scroll();
        if (std::abs(left) <= 1.0f) {
            return;
        }

        // The box goes the rest of the way while the screen has room for it. Then its far end
        // comes nearer, which gives it more to scroll.
        if (left > 0.0f) {
            const float moved = std::clamp(top - edge, 0.0f, left);
            top -= moved;
            bottom -= left;
        } else {
            const float moved = std::clamp(screen - edge - bottom, 0.0f, -left);
            top -= left;
            bottom += moved;
        }
        const float height = std::max(bottom - top, element_height);

        const auto local = [&](Rml::PropertyId id) {
            const Rml::Property* const property = box->GetLocalProperty(id);
            return property != nullptr ? std::optional(*property) : std::nullopt;
        };
        m_placed = Placed{.box = box->GetObserverPtr(),
                          .max_height = local(Rml::PropertyId::MaxHeight),
                          .margin_top = local(Rml::PropertyId::MarginTop)};
        const Rml::ComputedValues& values = box->GetComputedValues();
        const float frame = values.box_sizing() == Rml::Style::BoxSizing::BorderBox
                                ? 0.0f
                                : box->GetBox().GetSize(Rml::BoxArea::Border).y -
                                      box->GetBox().GetSize(Rml::BoxArea::Content).y;
        box->SetProperty(Rml::PropertyId::MaxHeight,
                         Rml::Property(std::max(height - frame, 0.0f), Rml::Unit::PX));
        lay_out();
        // From where its new height puts it.
        const float margin = box->GetBox().GetEdge(Rml::BoxArea::Margin, Rml::BoxEdge::Top);
        box->SetProperty(Rml::PropertyId::MarginTop,
                         Rml::Property(margin + top - on_screen(*box, 0.0f).y, Rml::Unit::PX));
        lay_out();
        (void)scroll();
    }

    // Gives the box place_held moved its style sheet's place and height again.
    void release_box() {
        if (Rml::Element* const box = m_placed.box.get()) {
            const auto restore = [&](Rml::PropertyId id,
                                     const std::optional<Rml::Property>& before) {
                if (before.has_value()) {
                    box->SetProperty(id, *before);
                } else {
                    box->RemoveProperty(id);
                }
            };
            restore(Rml::PropertyId::MaxHeight, m_placed.max_height);
            restore(Rml::PropertyId::MarginTop, m_placed.margin_top);
        }
        m_placed = {};
    }

    // Follows the pointer, and while it drags a scrolling element's contents, as a finger does,
    // moves them. True while it does, when nothing else may see the pointer move.
    bool drag_scroll(float y) {
        const float moved = y - m_pointer_y;
        m_pointer_y = y;
        if (!m_scroller) {
            return false;
        }
        float distance = moved;
        if (!m_scrolling) {
            distance = y - m_drag_start;
            if (std::abs(distance) <= 8.0f * m_display_scale) {
                return false;
            }
            m_scrolling = true;
            // The press was the start of a drag, so letting go clicks nothing.
            m_context->ProcessMouseLeave();
        }
        m_scroller->SetScrollTop(m_scroller->GetScrollTop() - distance);
        return true;
    }

    // Buttons take the focus, as form controls do, and every element that takes it steps to the
    // nearest one in the direction asked, unless the document's style sheet says otherwise with
    // tab-index or nav (ADR 0073).
    static void prepare_navigation(Rml::ElementDocument& document) {
        // Applies the style sheet, so its own tab-index and nav are seen.
        document.UpdateDocument();
        Rml::ElementList buttons;
        document.GetElementsByTagName(buttons, "button");
        for (Rml::Element* const button : buttons) {
            if (button->GetLocalProperty(Rml::PropertyId::TabIndex) == nullptr) {
                button->SetProperty(Rml::PropertyId::TabIndex,
                                    Rml::Property(Rml::Style::TabIndex::Auto));
            }
        }
        document.UpdateDocument();
        for (Rml::Element* element = document.FindNextTabElement(&document, true, false);
             element != nullptr && element != &document;
             element = document.FindNextTabElement(element, true, false)) {
            const bool has_nav = std::ranges::any_of(
                std::array{Rml::PropertyId::NavUp, Rml::PropertyId::NavDown,
                           Rml::PropertyId::NavLeft, Rml::PropertyId::NavRight},
                [&](Rml::PropertyId id) { return element->GetLocalProperty(id) != nullptr; });
            if (!has_nav) {
                element->SetProperty("nav", "auto");
            }
        }
    }

    // The focused element, if it is in a visible document of this interface and takes the focus,
    // rather than a document itself or an element of one hidden.
    Rml::Element* focused() const {
        Rml::Element* const focus = m_context->GetFocusElement();
        if (focus == nullptr) {
            return nullptr;
        }
        Rml::ElementDocument* const document = focus->GetOwnerDocument();
        if (document == nullptr || focus == document || !document->IsVisible() ||
            !m_by_element.contains(document) || !focus->IsVisible(true) ||
            focus->GetComputedValues().tab_index() != Rml::Style::TabIndex::Auto) {
            return nullptr;
        }
        return focus;
    }

    static bool is_text_field(Rml::Element& element) {
        if (element.GetTagName() == "textarea") {
            return true;
        }
        if (element.GetTagName() != "input") {
            return false;
        }
        const Rml::String type = element.GetAttribute<Rml::String>("type", "text");
        return type == "text" || type == "password";
    }

    // Puts the caret after a field's text the first time the focus gets there without a press, as
    // from a gamepad, for typing to go on from it. RmlUi starts it before the text, and moves it
    // only in the field with the focus.
    void enter_field(Rml::Element& field) {
        if (!is_text_field(field) || std::ranges::find(m_entered, &field) != m_entered.end()) {
            return;
        }
        m_entered.push_back(&field);
        constexpr int k_end = std::numeric_limits<int>::max();
        if (auto* const area = rmlui_dynamic_cast<Rml::ElementFormControlTextArea*>(&field)) {
            area->SetSelectionRange(k_end, k_end);
        } else if (auto* const input = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(&field)) {
            input->SetSelectionRange(k_end, k_end);
        }
    }

    void update_modifiers(const platform::KeyChanged& event) {
        using platform::Key;
        const auto set = [&](Key left, Key right, int flag) {
            if (event.key == left || event.key == right) {
                m_modifiers = event.pressed ? (m_modifiers | flag) : (m_modifiers & ~flag);
            }
        };
        set(Key::LeftControl, Key::RightControl, Rml::Input::KM_CTRL);
        set(Key::LeftShift, Key::RightShift, Rml::Input::KM_SHIFT);
        set(Key::LeftAlt, Key::RightAlt, Rml::Input::KM_ALT);
    }

    Document* find(DocumentHandle document) {
        return m_documents.get(handle_cast<Document>(document));
    }

    // The way a document's lines run where neither an element's dir attribute nor, with Auto, the
    // line itself says (ADR 0107).
    void direct(Rml::ElementDocument& document) const {
        document.SetClass("dream_rtl", m_right_to_left);
        if (m_right_to_left) {
            document.SetProperty("-rmlui-direction", "rtl");
        } else {
            document.RemoveProperty("-rmlui-direction");
        }
    }

    // Gives each data-text element below `element` its key's text (ADR 0100).
    void translate(Rml::Element& element) {
        const Rml::Variant* const key = element.GetAttribute("data-text");
        if (key != nullptr) {
            const std::string text = m_translate(key->Get<Rml::String>());
            element.SetInnerRML(Rml::StringUtilities::EncodeRml(text));
            return;
        }
        for (int index = 0; index < element.GetNumChildren(); ++index) {
            if (Rml::Element* const child = element.GetChild(index)) {
                translate(*child);
            }
        }
    }

    Rml::Element* find_element(DocumentHandle document, std::string_view id) const {
        const Document* const found = m_documents.get(handle_cast<Document>(document));
        return found == nullptr ? nullptr : found->element->GetElementById(std::string(id));
    }

    static bool is_checkbox(const Rml::Element& element) {
        return element.GetTagName() == "input" &&
               element.GetAttribute<Rml::String>("type", "") == "checkbox";
    }

    static core::Error missing(std::string_view id) {
        return core::Error{core::ErrorCode::NotFound,
                           std::string("No element with id '") + std::string(id) + "'"};
    }

    std::unique_ptr<Bridge> m_bridge;
    std::unique_ptr<DirectedFontEngine> m_font_engine;
    Rml::Context* m_context = nullptr;
    Margins m_margins;
    core::HandlePool<Document> m_documents;
    std::unordered_map<Rml::ElementDocument*, DocumentHandle> m_by_element;
    std::function<std::string(std::string_view key)> m_translate;
    std::vector<UiEvent> m_pending;
    std::vector<UiEvent> m_events;
    // Controls set_value changed, whose Change events are the game's own.
    std::vector<Rml::Element*> m_quiet_changes;
    // Text fields whose caret has been placed, by enter_field or a press.
    std::vector<Rml::Element*> m_entered;
    int m_modifiers = 0;
    float m_text_scale = 1.0f;
    float m_display_scale = 1.0f;
    // What hold_in_place holds until the next update: an element, and the height on the screen
    // where the point `fraction` of the way down it stays.
    struct Held {
        Rml::ObserverPtr<Rml::Element> element;
        float y = 0.0f;
        float fraction = 0.5f;
    };
    Held m_held;
    // The box place_held moved, and its element's own properties before.
    struct Placed {
        Rml::ObserverPtr<Rml::Element> box;
        std::optional<Rml::Property> max_height;
        std::optional<Rml::Property> margin_top;
    };
    Placed m_placed;
    // Where the pointer is and where it was pressed, and what a drag from there scrolls.
    float m_pointer_x = 0.0f;
    float m_pointer_y = 0.0f;
    float m_drag_start = 0.0f;
    Rml::ObserverPtr<Rml::Element> m_scroller;
    bool m_scrolling = false;
    // Whether documents changed since focus_first last found nothing to focus.
    bool m_search_focus = true;
    // Whether the last arrow key pressed focused a menu's first element, so its release is ours.
    bool m_arrow_focused = false;
    bool m_initialised = false;
    bool m_has_font = false;
    bool m_right_to_left = false;
};

core::Result<std::unique_ptr<GameUi>> create(const core::Config& /*config*/) {
    if (g_in_use) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "RmlUi supports one game interface at a time"};
    }
    return std::unique_ptr<GameUi>{std::make_unique<RmlUiGameUi>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_ui_rmlui(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<GameUi>{.name = "rmlui", .create = &create});
}

} // namespace dream::modules
