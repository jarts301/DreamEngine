// A game's text in several languages (ADR 0098). The sample's text is in English, Spanish and
// Polish, in gettext's .po files; it starts in the system's language if it is one of them, shows
// its text in each, and prints it. Nothing is drawn. With `null`, every key shows as itself.

#include "dream/runtime/localization.h"
#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"

#include <cstdint>
#include <cstdio>
#include <format>
#include <initializer_list>
#include <memory>
#include <string>

using namespace dream;

namespace {

class LocalizationGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        m_quit_after_frames =
            app.config().get_int("localization_sample.quit_after_frames").value_or(0);
        if (const core::Result<void> started = m_text.initialize(app); !started.has_value()) {
            return started;
        }
        const std::string system = m_text.language();
        if (system.empty()) {
            m_report = std::format("localization: system=none {}", texts());
            return {};
        }
        m_report = "localization:";
        for (const std::string& language : m_text.languages()) {
            if (const core::Result<void> switched = m_text.set_language(language);
                !switched.has_value()) {
                return switched;
            }
            const std::string shown = texts();
            DREAM_LOG_INFO("{}: {}", language, shown);
            m_report += std::format(" {}=[{}]", language, shown);
        }
        // Back to the player's language, as the game would show it.
        if (const core::Result<void> switched = m_text.set_language(system);
            !switched.has_value()) {
            return switched;
        }
        m_report += std::format(" system={}", system);
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& /*time*/) override {
        ++m_frames;
        if (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames) {
            app.request_quit();
        }
    }

    void on_stop(runtime::App& /*app*/) override {
        DREAM_LOG_INFO("{}", m_report);
        std::puts(m_report.c_str());
    }

private:
    // The sample's text in the language in use: a button, a count in each plural form Polish has,
    // a greeting with a name, and a message only the default language has.
    [[nodiscard]] std::string texts() const {
        if (m_text.language().empty()) {
            return std::format("{} / {} / {} / {}", m_text.text("menu.start"),
                               m_text.plural("coins", 2), m_text.text("greeting"),
                               m_text.text("credits"));
        }
        std::string shown = m_text.text("menu.start");
        for (const std::uint64_t count : std::initializer_list<std::uint64_t>{1, 2, 5, 22}) {
            shown += " / " + m_text.plural("coins", count);
        }
        shown += " / " + m_text.text("greeting", {{"name", "Ana"}});
        shown += " / " + m_text.text("credits");
        return shown;
    }

    runtime::Localization m_text;
    std::string m_report;
    std::int64_t m_quit_after_frames = 0;
    std::int64_t m_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<LocalizationGame>();
}
