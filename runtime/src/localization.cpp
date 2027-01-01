#include "dream/runtime/localization.h"

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/event_bus.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace dream::runtime {
namespace {

// Language tags compare without case, with "_" as "-": "pt_br" is "pt-BR".
std::string normalized(std::string_view tag) {
    std::string result(tag);
    for (char& c : result) {
        if (c == '_') {
            c = '-';
        } else if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return result;
}

std::string base_of(std::string_view tag) {
    const std::string tag_text = normalized(tag);
    return tag_text.substr(0, tag_text.find('-'));
}

} // namespace

std::string Localization::choose(std::span<const std::string> available,
                                 std::span<const std::string> preferred,
                                 std::string_view fallback) {
    for (const std::string& wanted : preferred) {
        for (const std::string& language : available) {
            if (normalized(language) == normalized(wanted)) {
                return language;
            }
        }
        // The same language in another region: the general one first, as "es" for "es-MX".
        const std::string base = base_of(wanted);
        for (const std::string& language : available) {
            if (normalized(language) == base) {
                return language;
            }
        }
        for (const std::string& language : available) {
            if (base_of(language) == base) {
                return language;
            }
        }
    }
    return std::string(fallback);
}

bool Localization::is_right_to_left(std::string_view language) {
    static constexpr std::array<std::string_view, 6> k_scripts{"adlm", "arab", "hebr",
                                                               "nkoo", "syrc", "thaa"};
    // "iw" and "ji" are older tags of Hebrew and Yiddish, which some systems still give.
    static constexpr std::array<std::string_view, 14> k_languages{
        "ar", "arc", "ckb", "dv", "fa", "he", "iw", "ji", "nqo", "ps", "sd", "ug", "ur", "yi"};
    const std::string tag = normalized(language);
    const std::string base = base_of(language);
    // The script is the four-letter part after the language.
    for (std::size_t start = base.size() + 1; start < tag.size();) {
        const std::size_t end = std::min(tag.find('-', start), tag.size());
        if (end - start == 4 && tag[start] >= 'a') {
            return std::ranges::find(k_scripts, std::string_view(tag).substr(start, 4)) !=
                   k_scripts.end();
        }
        start = end + 1;
    }
    return std::ranges::find(k_languages, std::string_view(base)) != k_languages.end();
}

core::Result<void> Localization::initialize(App& app) {
    if (!app.has_module<localization::CatalogFormat>()) {
        DREAM_LOG_INFO("The project lists no localization module, so keys show as themselves");
        return {};
    }
    core::Result<std::unique_ptr<localization::CatalogFormat>> format =
        app.create_module<localization::CatalogFormat>();
    if (!format.has_value()) {
        return format.error();
    }
    return initialize(app, std::move(format).value());
}

core::Result<void> Localization::initialize(App& app,
                                            std::unique_ptr<localization::CatalogFormat> format) {
    if (format == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Localization needs a format"};
    }
    const core::Config& config = app.config();
    m_folder =
        std::string(config.get_string("localization.folder").value_or("assets:/localization"));
    m_languages.clear();
    if (config.contains("localization.languages")) {
        const auto listed = config.get_string_list("localization.languages");
        if (!listed.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'localization.languages' must be a list of language tags"};
        }
        for (const std::string_view language : *listed) {
            m_languages.emplace_back(language);
        }
    }
    m_default = std::string(config.get_string("localization.default")
                                .value_or(m_languages.empty() ? "" : m_languages.front()));
    if (!m_languages.empty() && std::ranges::find(m_languages, m_default) == m_languages.end()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("The default language '{}' isn't among "
                                       "'localization.languages'",
                                       m_default)};
    }
    m_fonts.clear();
    for (const std::string_view language : config.keys_in("localization.fonts")) {
        const std::optional<std::string_view> path =
            config.get_string(std::format("localization.fonts.{}", language));
        if (!path.has_value()) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Setting 'localization.fonts.{}' must be a path", language)};
        }
        m_fonts.emplace_back(language, *path);
    }

    m_format = std::move(format);
    m_app = &app;
    m_files = &app.files();
    m_default_catalog.reset();
    m_catalog.reset();
    m_language.clear();
    if (m_languages.empty()) {
        return {};
    }
    core::Result<localization::Catalog> fallback = load(m_default);
    if (!fallback.has_value()) {
        return fallback.error();
    }
    m_default_catalog = std::move(fallback).value();
    const std::vector<std::string> preferred = app.platform().preferred_languages();
    const std::string chosen = choose(m_languages, preferred, m_default);
    DREAM_LOG_INFO("Showing text in '{}' (the system prefers {})", chosen,
                   preferred.empty() ? std::string("nothing it says") : preferred.front());
    return set_language(chosen);
}

core::Result<localization::Catalog> Localization::load(std::string_view language) const {
    if (m_format->file_extension().empty()) {
        return m_format->parse({});
    }
    const std::string path =
        std::format("{}/{}.{}", m_folder, language, m_format->file_extension());
    const core::Result<std::vector<std::byte>> bytes = m_files->read(path);
    if (!bytes.has_value()) {
        return core::Error{bytes.error().code,
                           std::format("Could not read '{}': {}", path, bytes.error().message)};
    }
    core::Result<localization::Catalog> catalog = m_format->parse(std::string_view(
        reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
    if (!catalog.has_value()) {
        return core::Error{catalog.error().code,
                           std::format("'{}': {}", path, catalog.error().message)};
    }
    // The engine's text, if the game ships it, under the game's own.
    const std::string engine_path =
        std::format("{}/{}.{}", k_engine_folder, language, m_format->file_extension());
    if (const core::Result<std::vector<std::byte>> engine_bytes = m_files->read(engine_path);
        engine_bytes.has_value()) {
        core::Result<localization::Catalog> engine = m_format->parse(
            std::string_view(reinterpret_cast<const char*>(engine_bytes.value().data()),
                             engine_bytes.value().size()));
        if (!engine.has_value()) {
            return core::Error{engine.error().code,
                               std::format("'{}': {}", engine_path, engine.error().message)};
        }
        catalog.value().messages.merge(engine.value().messages);
    }
    return catalog;
}

bool Localization::has(std::string_view key) const {
    for (const std::optional<localization::Catalog>* catalog : {&m_catalog, &m_default_catalog}) {
        if (catalog->has_value() && (*catalog)->messages.contains(key)) {
            return true;
        }
    }
    return false;
}

core::Result<void> Localization::set_language(std::string_view language) {
    if (m_format == nullptr || std::ranges::find(m_languages, language) == m_languages.end()) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("The project has no language '{}'", language)};
    }
    if (language == m_default) {
        m_catalog.reset();
    } else {
        core::Result<localization::Catalog> catalog = load(language);
        if (!catalog.has_value()) {
            return catalog.error();
        }
        m_catalog = std::move(catalog).value();
    }
    const bool changed = m_language != language;
    m_language = std::string(language);
    m_missing.clear();
    if (changed && m_app != nullptr) {
        m_app->events().publish(LanguageChanged{m_language});
    }
    return {};
}

const std::vector<std::string>* Localization::find(std::string_view key,
                                                   const localization::Catalog** from) const {
    for (const std::optional<localization::Catalog>* catalog : {&m_catalog, &m_default_catalog}) {
        if (!catalog->has_value()) {
            continue;
        }
        const auto found = (*catalog)->messages.find(key);
        if (found != (*catalog)->messages.end()) {
            *from = &**catalog;
            return &found->second;
        }
    }
    // With `null`, keys showing as themselves is what the game asked for.
    const bool reads_files = m_format != nullptr && !m_format->file_extension().empty();
    if (reads_files && !m_languages.empty() && m_missing.emplace(key).second) {
        DREAM_LOG_WARNING("No text for '{}' in '{}' or '{}'", key, m_language, m_default);
    }
    return nullptr;
}

std::string Localization::fill(
    std::string_view message,
    const std::function<std::optional<std::string>(std::string_view name)>& value_of) {
    std::string result;
    result.reserve(message.size());
    for (std::size_t index = 0; index < message.size(); ++index) {
        const char c = message[index];
        if ((c == '{' || c == '}') && index + 1 < message.size() && message[index + 1] == c) {
            result += c;
            ++index;
            continue;
        }
        if (c == '{') {
            const std::size_t close = message.find('}', index);
            if (close != std::string_view::npos) {
                if (const auto value = value_of(message.substr(index + 1, close - index - 1))) {
                    result += *value;
                    index = close;
                    continue;
                }
            }
        }
        result += c;
    }
    return result;
}

std::string Localization::fill_in(std::string_view message, std::initializer_list<TextArg> args,
                                  const std::string* count) {
    return fill(message, [&](std::string_view name) -> std::optional<std::string> {
        // The last of a name counts, and any before the count.
        for (const TextArg* arg = args.end(); arg != args.begin();) {
            if ((--arg)->name == name) {
                return arg->value;
            }
        }
        return count != nullptr && name == "n" ? std::optional(*count) : std::nullopt;
    });
}

std::string_view Localization::message(std::string_view key) const {
    const localization::Catalog* from = nullptr;
    const std::vector<std::string>* forms = find(key, &from);
    return forms != nullptr && !forms->empty() ? std::string_view(forms->front())
                                               : std::string_view();
}

std::string Localization::text(std::string_view key, std::initializer_list<TextArg> args) const {
    const localization::Catalog* from = nullptr;
    const std::vector<std::string>* forms = find(key, &from);
    if (forms == nullptr || forms->empty()) {
        return std::string(key);
    }
    return fill_in(forms->front(), args, nullptr);
}

std::string Localization::plural(std::string_view key, std::uint64_t count,
                                 std::initializer_list<TextArg> args) const {
    const std::string count_text = std::to_string(count);
    const localization::Catalog* from = nullptr;
    const std::vector<std::string>* forms = find(key, &from);
    if (forms == nullptr || forms->empty()) {
        return fill_in(std::format("{} {{n}}", key), args, &count_text);
    }
    std::size_t form = from->plural_form ? from->plural_form(count) : (count != 1 ? 1 : 0);
    form = std::min(form, forms->size() - 1);
    return fill_in((*forms)[form], args, &count_text);
}

std::optional<std::string> Localization::font() const {
    for (const auto& [language, path] : m_fonts) {
        if (language == m_language) {
            return path;
        }
    }
    return std::nullopt;
}

} // namespace dream::runtime
