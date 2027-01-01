#pragma once

#include "dream/core/result.h"
#include "dream/localization/localization.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;
class VirtualFileSystem;

// Published on the App's event bus when Localization::set_language changes the language, so text
// shown can follow, as UserInterface's documents do (ADR 0100).
struct LanguageChanged {
    std::string language;
};

// A value for a message's placeholder: "{name}" in the message becomes `value`.
struct TextArg {
    std::string_view name;
    std::string value;
};

// A game's text in the player's language (ADR 0098). The project lists its languages, and each
// has a file in the localization module's format:
//
//     [modules.windows]
//     localization = ["po"]
//
//     [localization]
//     languages = ["en", "es", "pl"]          # assets:/localization/en.po, es.po and pl.po.
//     default = "en"                          # The first language if unset.
//     folder = "assets:/localization"         # The default.
//
//     [localization.fonts]
//     ja = "assets:/fonts/NotoSansJP.otf"     # A font for a language the game's own lacks.
//
//     m_text.initialize(app);                 // The system's language, if the game has it.
//     ui.set_text(menu, "start", m_text.text("menu.start"));
//     m_text.plural("coins", 3);              // "{n} coins" becomes "3 coins".
//     m_text.text("greeting", {{"name", player}});
//
// A key missing from the language falls back to the default language's message, and then to the
// key itself, so a missing translation shows something rather than nothing. Without a module, or
// with `null`, every key shows as itself.
//
// The engine's own text, such as its settings menu's (ADR 0101), is in
// assets:/dream/localization, read under the game's: a game's file can give any of its keys
// another message, and give text in languages the engine lacks.
class Localization {
public:
    // Where the engine's own text is, one file per language as the game's.
    static constexpr std::string_view k_engine_folder = "assets:/dream/localization";

    Localization() = default;

    Localization(const Localization&) = delete;
    Localization& operator=(const Localization&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void>
    initialize(App& app, std::unique_ptr<localization::CatalogFormat> format);

    // Switches to one of the project's languages, as from a settings menu; the game keeps the
    // player's choice and passes it here on the next run. Publishes LanguageChanged when the
    // language is another.
    [[nodiscard]] core::Result<void> set_language(std::string_view language);

    // The language in use, such as "es"; empty without languages.
    [[nodiscard]] const std::string& language() const noexcept {
        return m_language;
    }

    // Whether the language in use is written right to left, as the tag says (ADR 0107).
    [[nodiscard]] bool is_right_to_left() const {
        return is_right_to_left(m_language);
    }

    // Whether a language is, such as "ar", "he" and "fa-IR". A script in the tag decides first:
    // "az-Arab" is, and "ur-Latn" isn't.
    [[nodiscard]] static bool is_right_to_left(std::string_view language);

    [[nodiscard]] std::span<const std::string> languages() const noexcept {
        return m_languages;
    }

    // The message of `key`, with its placeholders filled in. "{{" and "}}" stand for braces.
    [[nodiscard]] std::string text(std::string_view key,
                                   std::initializer_list<TextArg> args = {}) const;

    // The message of `key` as the file has it, its placeholders not filled in, for `fill`. Empty
    // without one. Valid until the language changes.
    [[nodiscard]] std::string_view message(std::string_view key) const;

    // Fills in a message's placeholders with what `value_of` gives for each name, and leaves those
    // it gives nothing for. "{{" and "}}" stand for braces.
    [[nodiscard]] static std::string
    fill(std::string_view message,
         const std::function<std::optional<std::string>(std::string_view name)>& value_of);

    // Whether the language in use, or the default language, has a message for `key`.
    [[nodiscard]] bool has(std::string_view key) const;

    // The message of `key` in the plural form `count` takes in the language, with "{n}" filled in
    // as `count`, and the other placeholders from `args`.
    [[nodiscard]] std::string plural(std::string_view key, std::uint64_t count,
                                     std::initializer_list<TextArg> args = {}) const;

    // The font the project gives the language in use, to load before its text is shown, if any.
    [[nodiscard]] std::optional<std::string> font() const;

    // Which of `available` suits a player whose system prefers `preferred`, in order: the same
    // tag, then the same language in another region, as "es" for "es-MX"; else `fallback`.
    [[nodiscard]] static std::string choose(std::span<const std::string> available,
                                            std::span<const std::string> preferred,
                                            std::string_view fallback);

private:
    [[nodiscard]] core::Result<localization::Catalog> load(std::string_view language) const;
    [[nodiscard]] const std::vector<std::string>* find(std::string_view key,
                                                       const localization::Catalog** from) const;
    [[nodiscard]] static std::string fill_in(std::string_view message,
                                             std::initializer_list<TextArg> args,
                                             const std::string* count);

    std::unique_ptr<localization::CatalogFormat> m_format;
    App* m_app = nullptr;
    const VirtualFileSystem* m_files = nullptr;
    std::string m_folder;
    std::vector<std::string> m_languages;
    std::string m_default;
    std::string m_language;
    std::vector<std::pair<std::string, std::string>> m_fonts;
    std::optional<localization::Catalog> m_default_catalog;
    std::optional<localization::Catalog> m_catalog;
    // Keys already reported missing, so each is logged once.
    mutable std::set<std::string, std::less<>> m_missing;
};

} // namespace dream::runtime
