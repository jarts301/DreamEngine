#include "dream/runtime/settings_menu.h"

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/numbers.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/consent.h"
#include "dream/runtime/display.h"
#include "dream/runtime/graphics_quality.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <span>
#include <utility>
#include <vector>

namespace dream::runtime {
namespace {

struct BusRow {
    audio::Bus bus;
    std::string_view id;    // The slider's id; its amount is "<id>_amount".
    std::string_view saved; // The key in [audio] of the preferences.
};

constexpr std::array<BusRow, 3> k_buses{{
    {audio::Bus::Music, "dream_music", "music"},
    {audio::Bus::Effects, "dream_effects", "effects"},
    {audio::Bus::Interface, "dream_interface", "interface"},
}};

struct ConsentRow {
    consent::Purpose purpose;
    std::string_view id; // The checkbox's id; its row is "<id>_row".
};

constexpr std::array<ConsentRow, 3> k_consents{{
    {consent::Purpose::Analytics, "dream_analytics"},
    {consent::Purpose::CrashReports, "dream_crash_reports"},
    {consent::Purpose::PersonalizedAds, "dream_personalized_ads"},
}};

// Languages' names in themselves, for the language row.
constexpr std::array<std::pair<std::string_view, std::string_view>, 20> k_language_names{{
    {"ar", "العربية"},
    {"de", "Deutsch"},
    {"en", "English"},
    {"es", "Español"},
    {"fa", "فارسی"},
    {"fr", "Français"},
    {"he", "עברית"},
    {"id", "Bahasa Indonesia"},
    {"it", "Italiano"},
    {"ja", "日本語"},
    {"ko", "한국어"},
    {"nl", "Nederlands"},
    {"pl", "Polski"},
    {"pt", "Português"},
    {"pt-BR", "Português (Brasil)"},
    {"ru", "Русский"},
    {"tr", "Türkçe"},
    {"ur", "اردو"},
    {"uk", "Українська"},
    {"zh", "中文"},
}};

// What the text size row steps through.
constexpr std::array<float, 4> k_text_scales{1.0f, 1.25f, 1.5f, 2.0f};

// What the frame limit row steps through, 0 for none.
constexpr std::array<std::uint32_t, 4> k_frame_limits{0, 30, 60, 120};

std::string percent(float volume) {
    return std::format("{}%", static_cast<int>(std::lround(volume * 100.0f)));
}

// A slider's value, from 0 to 1.
std::optional<float> slider_value(std::string_view text) {
    float value = 0.0f;
    // core's parse_number, as Apple's library reads floats only from macOS 26 (ADR 0084).
    const auto [end, error] = core::parse_number(text.data(), text.data() + text.size(), value);
    if (error != std::errc{}) {
        return std::nullopt;
    }
    return std::clamp(value, 0.0f, 1.0f);
}

} // namespace

SettingsMenu::~SettingsMenu() {
    // First, so no event reaches a menu partly gone.
    m_ui_events.reset();
    m_language_changed.reset();
    m_quality_changed.reset();
    m_mode_changed.reset();
    m_consent_changed.reset();
}

core::Result<SettingsMenu::Preferences> SettingsMenu::parse(std::string_view text) {
    const core::Result<core::Config> config = core::Config::parse(text);
    if (!config.has_value()) {
        return config.error();
    }
    Preferences preferences;
    for (const BusRow& row : k_buses) {
        const std::string key = std::format("audio.{}", row.saved);
        if (!config.value().contains(key)) {
            continue;
        }
        const std::optional<double> volume = config.value().get_float(key);
        if (!volume.has_value() || *volume < 0.0 || *volume > 1.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("'{}' must be a volume from 0 to 1", key)};
        }
        preferences.volumes[static_cast<std::size_t>(row.bus)] = static_cast<float>(*volume);
    }
    if (config.value().contains("localization.language")) {
        const std::optional<std::string_view> language =
            config.value().get_string("localization.language");
        if (!language.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "'localization.language' must be a language tag"};
        }
        preferences.language = std::string(*language);
    }
    if (config.value().contains("accessibility.text_scale")) {
        const std::optional<double> scale = config.value().get_float("accessibility.text_scale");
        if (!scale.has_value() || *scale < 0.5 || *scale > 3.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "'accessibility.text_scale' must be from 0.5 to 3"};
        }
        preferences.text_scale = static_cast<float>(*scale);
    }
    if (config.value().contains("accessibility.subtitles")) {
        preferences.subtitles = config.value().get_bool("accessibility.subtitles");
        if (!preferences.subtitles.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "'accessibility.subtitles' must be true or false"};
        }
    }
    if (config.value().contains("accessibility.subtitle_size")) {
        preferences.subtitle_size = parse_subtitle_size(
            config.value().get_string("accessibility.subtitle_size").value_or(""));
        if (!preferences.subtitle_size.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "'accessibility.subtitle_size' must be \"small\", \"medium\" or "
                               "\"large\""};
        }
    }
    if (config.value().contains("accessibility.color_vision")) {
        preferences.color_vision = parse_color_vision(
            config.value().get_string("accessibility.color_vision").value_or(""));
        if (!preferences.color_vision.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "'accessibility.color_vision' must be \"typical\", "
                               "\"protanopia\", \"deuteranopia\" or \"tritanopia\""};
        }
    }
    if (config.value().contains("accessibility.color_strength")) {
        const std::optional<double> strength =
            config.value().get_float("accessibility.color_strength");
        if (!strength.has_value() || *strength < 0.0 || *strength > 1.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "'accessibility.color_strength' must be from 0 to 1"};
        }
        preferences.color_strength = static_cast<float>(*strength);
    }
    if (config.value().contains("graphics.frame_limit")) {
        const std::optional<std::int64_t> limit = config.value().get_int("graphics.frame_limit");
        if (!limit.has_value() || *limit < 0 || *limit > 1000) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "'graphics.frame_limit' must be from 0, for none, to 1000"};
        }
        preferences.frame_limit = static_cast<std::uint32_t>(*limit);
    }
    return preferences;
}

std::string SettingsMenu::format(const Preferences& preferences) {
    std::string text = "# The player's choices in the settings menu (ADR 0101).\n";
    std::string volumes;
    for (const BusRow& row : k_buses) {
        if (const auto& volume = preferences.volumes[static_cast<std::size_t>(row.bus)]) {
            volumes += std::format("{} = {:.2f}\n", row.saved, *volume);
        }
    }
    if (!volumes.empty()) {
        text += "\n[audio]\n" + volumes;
    }
    if (preferences.language.has_value()) {
        text += std::format("\n[localization]\nlanguage = \"{}\"\n", *preferences.language);
    }
    std::string accessibility;
    if (preferences.text_scale.has_value()) {
        accessibility += std::format("text_scale = {:.2f}\n", *preferences.text_scale);
    }
    if (preferences.subtitles.has_value()) {
        accessibility += std::format("subtitles = {}\n", *preferences.subtitles);
    }
    if (preferences.subtitle_size.has_value()) {
        accessibility +=
            std::format("subtitle_size = \"{}\"\n", to_string(*preferences.subtitle_size));
    }
    if (preferences.color_vision.has_value()) {
        accessibility +=
            std::format("color_vision = \"{}\"\n", to_string(*preferences.color_vision));
    }
    if (preferences.color_strength.has_value()) {
        accessibility += std::format("color_strength = {:.2f}\n", *preferences.color_strength);
    }
    if (!accessibility.empty()) {
        text += "\n[accessibility]\n" + accessibility;
    }
    if (preferences.frame_limit.has_value()) {
        text += std::format("\n[graphics]\nframe_limit = {}\n", *preferences.frame_limit);
    }
    return text;
}

core::Result<void> SettingsMenu::initialize(App& app, UserInterface& interface,
                                            const SettingsMenuParts& parts,
                                            std::string_view document) {
    if (!interface.is_initialized()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "The settings menu needs an interface with a ui module"};
    }
    if (const core::Result<void> fonts = interface.load_engine_fonts(); !fonts.has_value()) {
        return fonts;
    }
    const core::Result<ui::DocumentHandle> loaded = interface.ui().load_document(document);
    if (!loaded.has_value()) {
        return loaded.error();
    }
    m_app = &app;
    m_interface = &interface;
    m_parts = parts;
    m_document = loaded.value();
    m_keep = app.config().get_bool("settings_menu.keep").value_or(true);
    interface.ui().hide(m_document);

    if (m_keep) {
        const core::Result<std::vector<std::byte>> saved = app.files().read(k_preferences_path);
        if (saved.has_value()) {
            const core::Result<Preferences> preferences = parse(std::string_view(
                reinterpret_cast<const char*>(saved.value().data()), saved.value().size()));
            if (!preferences.has_value()) {
                DREAM_LOG_WARNING("Ignoring '{}': {}", k_preferences_path,
                                  preferences.error().message);
            } else {
                apply(preferences.value());
            }
        }
    }

    m_ui_events = app.events().subscribe<UiEventPublished>(
        [this](const UiEventPublished& published) { on_event(published.event); });
    m_language_changed =
        app.events().subscribe<LanguageChanged>([this](const LanguageChanged&) { refresh(); });
    // The first run's measurement may end while the menu is open.
    m_quality_changed =
        app.events().subscribe<QualityChanged>([this](const QualityChanged&) { refresh(); });
    // The system's own controls can change it while the menu is open (ADR 0107). Display listens
    // since before the menu was made, so it already has the new mode.
    m_mode_changed = app.events().subscribe<platform::DisplayModeChanged>(
        [this](const platform::DisplayModeChanged&) { refresh(); });
    // A module's form answers later than the click that showed it (ADR 0108).
    m_consent_changed =
        app.events().subscribe<ConsentChanged>([this](const ConsentChanged&) { refresh(); });
    refresh();
    return {};
}

void SettingsMenu::apply(const Preferences& preferences) {
    if (m_parts.audio != nullptr) {
        for (const BusRow& row : k_buses) {
            if (const auto& volume = preferences.volumes[static_cast<std::size_t>(row.bus)]) {
                m_parts.audio->set_bus_volume(row.bus, *volume);
            }
        }
    }
    // A language the game no longer has keeps the one the system chose.
    if (m_parts.text != nullptr && preferences.language.has_value() &&
        std::ranges::find(m_parts.text->languages(), *preferences.language) !=
            m_parts.text->languages().end()) {
        if (const core::Result<void> set = m_parts.text->set_language(*preferences.language);
            !set.has_value()) {
            DREAM_LOG_WARNING("{}", set.error().message);
        }
    }
    if (m_parts.text_size && preferences.text_scale.has_value()) {
        m_interface->set_text_scale(*preferences.text_scale);
    }
    if (m_parts.subtitles != nullptr) {
        m_parts.subtitles->set_enabled(
            preferences.subtitles.value_or(m_parts.subtitles->enabled()));
        m_parts.subtitles->set_size(preferences.subtitle_size.value_or(m_parts.subtitles->size()));
    }
    if (m_parts.renderer != nullptr) {
        ColorFilter filter = m_parts.renderer->color_filter();
        filter.vision = preferences.color_vision.value_or(filter.vision);
        filter.strength = preferences.color_strength.value_or(filter.strength);
        m_parts.renderer->set_color_filter(filter);
    }
    if (m_parts.frame_limit && preferences.frame_limit.has_value()) {
        m_app->set_frame_limit(*preferences.frame_limit);
    }
}

void SettingsMenu::open() {
    if (m_interface == nullptr) {
        return;
    }
    refresh();
    m_interface->ui().show(m_document);
}

void SettingsMenu::close() {
    if (m_interface != nullptr) {
        m_interface->ui().hide(m_document);
    }
}

bool SettingsMenu::is_open() const {
    return m_interface != nullptr && m_interface->ui().is_visible(m_document);
}

std::string SettingsMenu::language_name(std::string_view tag) const {
    const std::string key = std::format("dream.language.{}", tag);
    if (m_parts.text != nullptr && m_parts.text->has(key)) {
        return m_parts.text->text(key);
    }
    for (const auto& [known, name] : k_language_names) {
        if (known == tag) {
            return std::string(name);
        }
    }
    return std::string(tag);
}

void SettingsMenu::on_event(const ui::UiEvent& event) {
    if (event.document != m_document) {
        return;
    }
    if (event.kind == ui::UiEvent::Kind::Click) {
        if (event.element_id == "dream_display_mode") {
            next_display_mode();
        } else if (event.element_id == "dream_resolution") {
            next_resolution();
        } else if (event.element_id == "dream_language") {
            next_language();
        } else if (event.element_id == "dream_text_size" ||
                   event.element_id == "dream_text_size_row") {
            // Each size lays the menu out anew, and the row stays under the finger that pressed
            // it. The whole row counts, as the button moves within it.
            (void)m_interface->ui().hold_in_place(m_document, "dream_text_size_row");
            next_text_size();
        } else if (event.element_id == "dream_subtitle_size") {
            next_subtitle_size();
        } else if (event.element_id == "dream_color_vision") {
            next_color_vision();
        } else if (event.element_id == "dream_quality") {
            next_quality();
        } else if (event.element_id == "dream_frame_limit") {
            next_frame_limit();
        } else if (event.element_id == "dream_back") {
            close();
            m_app->events().publish(SettingsMenuClosed{});
        }
    } else if (event.kind == ui::UiEvent::Kind::Change) {
        if (event.element_id == "dream_vsync" && m_parts.display != nullptr) {
            DisplaySettings settings = m_parts.display->settings();
            settings.vsync = !event.value.empty();
            if (const core::Result<void> applied = m_parts.display->apply(settings);
                !applied.has_value()) {
                DREAM_LOG_WARNING("{}", applied.error().message);
            }
        }
        if (event.element_id == "dream_show_subtitles" && m_parts.subtitles != nullptr) {
            m_parts.subtitles->set_enabled(!event.value.empty());
            save();
            refresh();
        }
        if (event.element_id == "dream_color_strength") {
            set_color_strength(event.value);
        }
        for (const ConsentRow& row : k_consents) {
            if (event.element_id == row.id && m_parts.consent != nullptr) {
                m_parts.consent->set(row.purpose, !event.value.empty());
                // As it was, until a module's form answers.
                refresh();
            }
        }
        for (const BusRow& row : k_buses) {
            if (event.element_id == row.id) {
                set_volume(row.bus, event.value);
            }
        }
    }
}

void SettingsMenu::refresh() {
    if (m_interface == nullptr) {
        return;
    }
    const bool modes = m_parts.display != nullptr && m_parts.display->supports_modes();
    show_row("dream_display_row", modes);
    show_row("dream_resolution_row",
             modes && m_parts.display->settings().mode == platform::DisplayMode::Fullscreen);
    show_row("dream_vsync_row", m_parts.display != nullptr);
    if (m_parts.display != nullptr) {
        const DisplaySettings& settings = m_parts.display->settings();
        switch (settings.mode) {
        case platform::DisplayMode::Windowed:
            set_text("dream_display_mode", label("dream.settings.windowed", "Windowed"));
            break;
        case platform::DisplayMode::Borderless:
            set_text("dream_display_mode", label("dream.settings.borderless", "Borderless"));
            break;
        case platform::DisplayMode::Fullscreen:
            set_text("dream_display_mode", label("dream.settings.fullscreen", "Full screen"));
            break;
        }
        if (modes && settings.mode == platform::DisplayMode::Fullscreen) {
            std::uint32_t width = settings.width;
            std::uint32_t height = settings.height;
            if (width == 0 || height == 0) {
                const std::vector<platform::Resolution> resolutions =
                    m_parts.display->resolutions();
                if (!resolutions.empty()) {
                    width = resolutions.front().width;
                    height = resolutions.front().height;
                }
            }
            set_text("dream_resolution", std::format("{} × {}", width, height));
        }
        (void)m_interface->ui().set_value(m_document, "dream_vsync", settings.vsync ? "1" : "");
    }

    for (const BusRow& row : k_buses) {
        show_row(std::format("{}_row", row.id), m_parts.audio != nullptr);
        if (m_parts.audio != nullptr) {
            const float volume = m_parts.audio->bus_volume(row.bus);
            (void)m_interface->ui().set_value(m_document, row.id, std::format("{:.2f}", volume));
            set_text(std::format("{}_amount", row.id), percent(volume));
        }
    }

    const bool languages = m_parts.text != nullptr && m_parts.text->languages().size() > 1;
    show_row("dream_language_row", languages);
    if (languages) {
        set_text("dream_language", language_name(m_parts.text->language()));
    }

    show_row("dream_text_size_row", m_parts.text_size);
    set_text("dream_text_size", percent(m_interface->text_scale()));
    // Larger text doesn't fit beside its control, so the style sheet puts it above.
    (void)m_interface->ui().set_class(m_document, "dream_panel", "dream_large_text",
                                      m_interface->text_scale() > 1.0f);

    const bool subtitles = m_parts.subtitles != nullptr;
    show_row("dream_subtitles_row", subtitles);
    show_row("dream_subtitle_size_row", subtitles && m_parts.subtitles->enabled());
    if (subtitles) {
        (void)m_interface->ui().set_value(m_document, "dream_show_subtitles",
                                          m_parts.subtitles->enabled() ? "1" : "");
        switch (m_parts.subtitles->size()) {
        case SubtitleSize::Small:
            set_text("dream_subtitle_size", label("dream.settings.small", "Small"));
            break;
        case SubtitleSize::Medium:
            set_text("dream_subtitle_size", label("dream.settings.medium", "Medium"));
            break;
        case SubtitleSize::Large:
            set_text("dream_subtitle_size", label("dream.settings.large", "Large"));
            break;
        }
    }
    const ColorFilter filter =
        m_parts.renderer != nullptr ? m_parts.renderer->color_filter() : ColorFilter{};
    show_row("dream_color_vision_row", m_parts.renderer != nullptr);
    show_row("dream_color_strength_row", filter.vision != ColorVision::Typical);
    if (m_parts.renderer != nullptr) {
        switch (filter.vision) {
        case ColorVision::Typical:
            set_text("dream_color_vision", label("dream.settings.typical", "As they are"));
            break;
        case ColorVision::Protanopia:
            set_text("dream_color_vision", label("dream.settings.protanopia", "For protanopia"));
            break;
        case ColorVision::Deuteranopia:
            set_text("dream_color_vision",
                     label("dream.settings.deuteranopia", "For deuteranopia"));
            break;
        case ColorVision::Tritanopia:
            set_text("dream_color_vision", label("dream.settings.tritanopia", "For tritanopia"));
            break;
        }
        (void)m_interface->ui().set_value(m_document, "dream_color_strength",
                                          std::format("{:.2f}", filter.strength));
        set_text("dream_color_strength_amount", percent(filter.strength));
    }
    // A renderer that draws every preset alike, such as one for 2D, has nothing to offer.
    const bool quality = m_parts.quality != nullptr && m_parts.quality->is_supported();
    show_row("dream_quality_row", quality);
    if (quality) {
        std::string name;
        switch (m_parts.quality->preset()) {
        case QualityPreset::Low:
            name = label("dream.settings.quality_low", "Low");
            break;
        case QualityPreset::Medium:
            name = label("dream.settings.quality_medium", "Medium");
            break;
        case QualityPreset::High:
            name = label("dream.settings.quality_high", "High");
            break;
        }
        set_text("dream_quality",
                 m_parts.quality->chosen().has_value()
                     ? name
                     : std::format("{} ({})", label("dream.settings.quality_automatic", "Auto"),
                                   name));
    }
    show_row("dream_frame_limit_row", m_parts.frame_limit);
    if (m_parts.frame_limit) {
        set_text("dream_frame_limit",
                 m_app->frame_limit() == 0 ? label("dream.settings.no_frame_limit", "No limit")
                                           : std::format("{} FPS", m_app->frame_limit()));
    }
    for (const ConsentRow& row : k_consents) {
        const bool used = m_parts.consent != nullptr && m_parts.consent->uses(row.purpose);
        show_row(std::format("{}_row", row.id), used);
        if (used) {
            (void)m_interface->ui().set_value(m_document, row.id,
                                              m_parts.consent->allowed(row.purpose) ? "1" : "");
        }
    }
    show_row("dream_controls", m_parts.controls);
}

void SettingsMenu::next_display_mode() {
    if (m_parts.display == nullptr || !m_parts.display->supports_modes()) {
        return;
    }
    DisplaySettings settings = m_parts.display->settings();
    switch (settings.mode) {
    case platform::DisplayMode::Windowed:
        settings.mode = platform::DisplayMode::Borderless;
        break;
    case platform::DisplayMode::Borderless:
        settings.mode = platform::DisplayMode::Fullscreen;
        // The first resolution the screen offers, rather than the window's size.
        settings.width = 0;
        settings.height = 0;
        settings.refresh_rate = 0.0f;
        break;
    case platform::DisplayMode::Fullscreen:
        settings.mode = platform::DisplayMode::Windowed;
        settings.width = 0;
        settings.height = 0;
        break;
    }
    if (const core::Result<void> applied = m_parts.display->apply(settings); !applied.has_value()) {
        DREAM_LOG_WARNING("{}", applied.error().message);
    }
    refresh();
}

void SettingsMenu::next_resolution() {
    if (m_parts.display == nullptr) {
        return;
    }
    const std::vector<platform::Resolution> resolutions = m_parts.display->resolutions();
    if (resolutions.empty()) {
        return;
    }
    DisplaySettings settings = m_parts.display->settings();
    // The screen lists a resolution once per refresh rate; each size is one step.
    std::vector<platform::Resolution> sizes;
    for (const platform::Resolution& resolution : resolutions) {
        if (std::ranges::none_of(sizes, [&](const platform::Resolution& seen) {
                return seen.width == resolution.width && seen.height == resolution.height;
            })) {
            sizes.push_back(resolution);
        }
    }
    // Largest first, so the next is smaller, wrapping round. An unset size is the first, which on a
    // dense screen may not be the largest.
    const auto current = std::ranges::find_if(sizes, [&](const platform::Resolution& size) {
        return size.width == settings.width && size.height == settings.height;
    });
    const std::size_t index =
        current == sizes.end() ? 0 : static_cast<std::size_t>(current - sizes.begin());
    const platform::Resolution& chosen = sizes[(index + 1) % sizes.size()];
    settings.width = chosen.width;
    settings.height = chosen.height;
    settings.refresh_rate = 0.0f;
    if (const core::Result<void> applied = m_parts.display->apply(settings); !applied.has_value()) {
        DREAM_LOG_WARNING("{}", applied.error().message);
    }
    refresh();
}

void SettingsMenu::next_language() {
    if (m_parts.text == nullptr) {
        return;
    }
    const std::span<const std::string> languages = m_parts.text->languages();
    const auto current = std::ranges::find(languages, m_parts.text->language());
    if (languages.size() < 2 || current == languages.end()) {
        return;
    }
    const std::string& next =
        std::next(current) == languages.end() ? languages.front() : *std::next(current);
    // Through LanguageChanged, the documents and this menu follow.
    if (const core::Result<void> set = m_parts.text->set_language(next); !set.has_value()) {
        DREAM_LOG_WARNING("{}", set.error().message);
        return;
    }
    save();
}

void SettingsMenu::next_text_size() {
    if (!m_parts.text_size) {
        return;
    }
    // The first larger than the one in use, or the first of all after the largest.
    const float current = m_interface->text_scale();
    const auto larger =
        std::ranges::find_if(k_text_scales, [&](float scale) { return scale > current + 0.01f; });
    m_interface->set_text_scale(larger == k_text_scales.end() ? k_text_scales.front() : *larger);
    save();
    refresh();
}

void SettingsMenu::next_subtitle_size() {
    if (m_parts.subtitles == nullptr) {
        return;
    }
    switch (m_parts.subtitles->size()) {
    case SubtitleSize::Small:
        m_parts.subtitles->set_size(SubtitleSize::Medium);
        break;
    case SubtitleSize::Medium:
        m_parts.subtitles->set_size(SubtitleSize::Large);
        break;
    case SubtitleSize::Large:
        m_parts.subtitles->set_size(SubtitleSize::Small);
        break;
    }
    save();
    refresh();
}

void SettingsMenu::next_color_vision() {
    if (m_parts.renderer == nullptr) {
        return;
    }
    ColorFilter filter = m_parts.renderer->color_filter();
    const auto next = (static_cast<std::size_t>(filter.vision) + 1) % k_color_visions.size();
    filter.vision = k_color_visions[next];
    m_parts.renderer->set_color_filter(filter);
    save();
    refresh();
}

void SettingsMenu::next_quality() {
    if (m_parts.quality == nullptr) {
        return;
    }
    // From the engine's choice up through the presets, and round to it again.
    const std::optional<QualityPreset> chosen = m_parts.quality->chosen();
    const std::size_t next = chosen.has_value() ? static_cast<std::size_t>(*chosen) + 1 : 0;
    m_parts.quality->choose(next < k_quality_presets.size()
                                ? std::optional(k_quality_presets[next])
                                : std::nullopt);
    refresh();
}

void SettingsMenu::next_frame_limit() {
    if (!m_parts.frame_limit) {
        return;
    }
    // The first higher than the one in use, or none after the highest.
    const auto higher = std::ranges::find_if(
        k_frame_limits, [&](std::uint32_t limit) { return limit > m_app->frame_limit(); });
    m_app->set_frame_limit(higher == k_frame_limits.end() ? 0 : *higher);
    save();
    refresh();
}

void SettingsMenu::set_color_strength(std::string_view value) {
    const std::optional<float> strength = slider_value(value);
    if (m_parts.renderer == nullptr || !strength.has_value()) {
        return;
    }
    ColorFilter filter = m_parts.renderer->color_filter();
    filter.strength = *strength;
    m_parts.renderer->set_color_filter(filter);
    set_text("dream_color_strength_amount", percent(filter.strength));
    save();
}

void SettingsMenu::set_volume(audio::Bus bus, std::string_view value) {
    if (m_parts.audio == nullptr) {
        return;
    }
    const std::optional<float> volume = slider_value(value);
    if (!volume.has_value()) {
        return;
    }
    m_parts.audio->set_bus_volume(bus, *volume);
    for (const BusRow& row : k_buses) {
        if (row.bus == bus) {
            set_text(std::format("{}_amount", row.id), percent(*volume));
        }
    }
    save();
}

void SettingsMenu::save() {
    if (!m_keep) {
        return;
    }
    Preferences preferences;
    if (m_parts.audio != nullptr) {
        for (const BusRow& row : k_buses) {
            preferences.volumes[static_cast<std::size_t>(row.bus)] =
                m_parts.audio->bus_volume(row.bus);
        }
    }
    if (m_parts.text != nullptr && !m_parts.text->language().empty()) {
        preferences.language = m_parts.text->language();
    }
    if (m_parts.text_size) {
        preferences.text_scale = m_interface->text_scale();
    }
    if (m_parts.subtitles != nullptr) {
        preferences.subtitles = m_parts.subtitles->enabled();
        preferences.subtitle_size = m_parts.subtitles->size();
    }
    if (m_parts.renderer != nullptr) {
        preferences.color_vision = m_parts.renderer->color_filter().vision;
        preferences.color_strength = m_parts.renderer->color_filter().strength;
    }
    if (m_parts.frame_limit) {
        preferences.frame_limit = m_app->frame_limit();
    }
    const std::string text = format(preferences);
    if (const core::Result<void> written =
            m_app->files().write(k_preferences_path, std::as_bytes(std::span(text)));
        !written.has_value()) {
        DREAM_LOG_WARNING("Could not keep the settings: {}", written.error().message);
    }
}

std::string SettingsMenu::label(std::string_view key, std::string_view english) const {
    if (m_parts.text != nullptr && m_parts.text->has(key)) {
        return m_parts.text->text(key);
    }
    return std::string(english);
}

void SettingsMenu::set_text(std::string_view id, std::string_view text) {
    (void)m_interface->ui().set_text(m_document, id, text);
}

void SettingsMenu::show_row(std::string_view id, bool shown) {
    (void)m_interface->ui().set_class(m_document, id, "dream_hidden", !shown);
}

} // namespace dream::runtime
