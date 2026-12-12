#include "dream/runtime/subtitles.h"

#include "dream/core/config.h"
#include "dream/runtime/app.h"
#include "dream/runtime/ui.h"

#include <algorithm>
#include <format>
#include <utility>

namespace dream::runtime {

std::string_view to_string(SubtitleSize size) noexcept {
    switch (size) {
    case SubtitleSize::Small:
        return "small";
    case SubtitleSize::Medium:
        return "medium";
    case SubtitleSize::Large:
        return "large";
    }
    return "medium";
}

std::optional<SubtitleSize> parse_subtitle_size(std::string_view name) noexcept {
    for (const SubtitleSize size :
         {SubtitleSize::Small, SubtitleSize::Medium, SubtitleSize::Large}) {
        if (name == to_string(size)) {
            return size;
        }
    }
    return std::nullopt;
}

core::Result<void> Subtitles::initialize(App& app, UserInterface& interface,
                                         std::string_view document) {
    if (!interface.is_initialized()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Subtitles need an interface with a ui module"};
    }
    const core::Config& config = app.config();
    if (config.contains("subtitles.enabled")) {
        const std::optional<bool> enabled = config.get_bool("subtitles.enabled");
        if (!enabled.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'subtitles.enabled' must be true or false"};
        }
        m_enabled = *enabled;
    }
    if (config.contains("subtitles.size")) {
        const std::optional<SubtitleSize> size =
            parse_subtitle_size(config.get_string("subtitles.size").value_or(""));
        if (!size.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'subtitles.size' must be \"small\", \"medium\" or "
                               "\"large\""};
        }
        m_size = *size;
    }
    if (const core::Result<void> fonts = interface.load_engine_fonts(); !fonts.has_value()) {
        return fonts;
    }
    const core::Result<ui::DocumentHandle> loaded = interface.ui().load_document(document);
    if (!loaded.has_value()) {
        return loaded.error();
    }
    m_interface = &interface;
    m_document = loaded.value();
    refresh();
    // Shown from the start, as showing a document brings it to the front and moves the focus.
    interface.ui().show(m_document);
    return {};
}

void Subtitles::show(std::string_view text, const Options& options) {
    if (text.empty()) {
        return;
    }
    if (m_lines.size() == k_lines) {
        m_lines.erase(m_lines.begin());
    }
    m_lines.push_back(Line{.speaker = std::string(options.speaker),
                           .text = std::string(text),
                           .seconds_left = options.seconds.value_or(reading_seconds(text))});
    refresh();
}

void Subtitles::clear() {
    if (!m_lines.empty()) {
        m_lines.clear();
        refresh();
    }
}

void Subtitles::update(float delta_seconds) {
    for (Line& line : m_lines) {
        line.seconds_left -= delta_seconds;
    }
    if (std::erase_if(m_lines, [](const Line& line) { return line.seconds_left <= 0.0f; }) > 0) {
        refresh();
    }
}

void Subtitles::set_enabled(bool enabled) {
    m_enabled = enabled;
    refresh();
}

void Subtitles::set_size(SubtitleSize size) {
    m_size = size;
    refresh();
}

float Subtitles::reading_seconds(std::string_view text) noexcept {
    // UTF-8's continuation bytes aren't characters of their own.
    const auto characters = std::ranges::count_if(
        text, [](char c) { return (static_cast<unsigned char>(c) & 0xc0u) != 0x80u; });
    return std::clamp(1.0f + static_cast<float>(characters) / 15.0f, 1.5f, 8.0f);
}

void Subtitles::refresh() {
    if (m_interface == nullptr) {
        return;
    }
    ui::GameUi& ui = m_interface->ui();
    constexpr std::string_view k_box = "dream_subtitles";
    (void)ui.set_class(m_document, k_box, "dream_hidden", !m_enabled || m_lines.empty());
    (void)ui.set_class(m_document, k_box, "dream_small", m_size == SubtitleSize::Small);
    (void)ui.set_class(m_document, k_box, "dream_large", m_size == SubtitleSize::Large);
    for (std::size_t index = 0; index < k_lines; ++index) {
        const bool used = index < m_lines.size();
        const std::string number = std::to_string(index + 1);
        (void)ui.set_class(m_document, "dream_line_" + number, "dream_hidden", !used);
        if (!used) {
            continue;
        }
        const Line& line = m_lines[index];
        (void)ui.set_class(m_document, "dream_speaker_" + number, "dream_hidden",
                           line.speaker.empty());
        (void)ui.set_text(m_document, "dream_speaker_" + number,
                          line.speaker.empty() ? std::string() : line.speaker + ":");
        (void)ui.set_text(m_document, "dream_text_" + number, line.text);
    }
}

} // namespace dream::runtime
