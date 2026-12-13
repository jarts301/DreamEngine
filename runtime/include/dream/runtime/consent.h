#pragma once

#include "dream/consent/consent.h"
#include "dream/core/config.h"
#include "dream/core/result.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream::runtime {

class App;

// Published on the App's event bus when the player's answer about `purpose` changes.
struct ConsentChanged {
    consent::Purpose purpose = consent::Purpose::Analytics;
    // Whether data may now be used for it.
    bool allowed = false;
};

// What the player agreed to about their data (ADR 0108): analytics, crash reports and personalized
// ads. Nothing is sent for a purpose until they agree, unless the project says otherwise:
//
//     [consent]
//     crash_reports = "opt_out"   # Allowed until the player refuses. "ask", the default, waits for
//                                 # them to agree. The same for analytics and personalized_ads.
//
// Where the law asks for consent, as in the EU, "opt_out" isn't enough.
//
//     m_consent.initialize(app);             // In on_start, before what asks it.
//     m_analytics.initialize(app, m_consent);
//     m_ads.use_consent(app, m_consent);
//     m_consent.request();                   // A module's own form, such as Apple's, if any.
//     ...
//     if (m_consent.needs_asking()) { /* Show the game's own screen, once; then, for each: */ }
//     m_consent.set(consent::Purpose::Analytics, agreed);
//     ...
//     m_consent.update();                    // Once a frame.
//
// SettingsMenu offers the player their answers again, given this in its parts. The answers are
// kept in user:/settings/consent.toml. Crash uploads start before the game does, and read that
// file and follow ConsentChanged by themselves.
class Consent {
public:
    static constexpr std::string_view k_answers_path = "user:/settings/consent.toml";

    enum class Answer : std::uint8_t { Unasked, Granted, Denied };
    using Answers = std::array<Answer, consent::k_purposes.size()>;

    Consent() = default;

    Consent(const Consent&) = delete;
    Consent& operator=(const Consent&) = delete;

    // Reads the kept answers, and creates the project's consent module if it lists one. Fails for
    // a project setting that doesn't read, or a module that can't start.
    [[nodiscard]] core::Result<void> initialize(App& app);
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<consent::ConsentService> service);

    // Takes the answers a module's form gave since the last call.
    void update();

    // Whether data may be used for `purpose`: the player agreed, or wasn't asked and the project
    // says "opt_out".
    [[nodiscard]] bool allowed(consent::Purpose purpose) const;

    [[nodiscard]] Answer answer(consent::Purpose purpose) const noexcept {
        return m_answers[static_cast<std::size_t>(purpose)];
    }

    // Whether the game uses data for `purpose`: it lists a module for it other than `null`.
    [[nodiscard]] bool uses(consent::Purpose purpose) const;

    // Whether the game's own screen should ask: it uses data for a purpose the player hasn't
    // answered and no module's form covers.
    [[nodiscard]] bool needs_asking() const;

    // Keeps the player's answer, given on a screen of the game's. For a purpose a module's form
    // covers, shows that form instead, since only it can take the answer.
    void set(consent::Purpose purpose, bool granted);

    // Shows the module's form if the player must still be asked. Call it at each start: the player
    // may have changed the answer in the system's settings since. Does nothing without a module.
    void request();

    // What an earlier run's answer allows, for what starts before the game. False if the project's
    // setting doesn't read.
    [[nodiscard]] static bool allowed_at_start(App& app, consent::Purpose purpose);

    // Reads and writes the kept answers' format. What doesn't read counts as not asked.
    [[nodiscard]] static Answers parse(std::string_view text);
    [[nodiscard]] static std::string format(const Answers& answers);

private:
    void keep(consent::Purpose purpose, bool granted);
    [[nodiscard]] bool covered(consent::Purpose purpose) const {
        return m_service != nullptr && m_service->covers(purpose);
    }

    App* m_app = nullptr;
    std::unique_ptr<consent::ConsentService> m_service;
    Answers m_answers{};
    // Which purposes are allowed before the player answers.
    std::array<bool, consent::k_purposes.size()> m_opt_out{};
    std::vector<consent::Event> m_events;
};

} // namespace dream::runtime
