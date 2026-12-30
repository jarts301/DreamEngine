#include "dream/runtime/consent.h"

#include "dream/ads/ads.h"
#include "dream/analytics/analytics.h"
#include "dream/core/log.h"
#include "dream/crash_upload/crash_upload.h"
#include "dream/runtime/app.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <utility>

namespace dream::runtime {
namespace {

using consent::Purpose;
using OptOut = std::array<bool, consent::k_purposes.size()>;

core::Result<OptOut> read_rules(const core::Config& config) {
    OptOut opt_out{};
    for (const Purpose purpose : consent::k_purposes) {
        const std::string key = std::format("consent.{}", to_string(purpose));
        if (!config.contains(key)) {
            continue;
        }
        const std::optional<std::string_view> rule = config.get_string(key);
        if (rule != "ask" && rule != "opt_out") {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("Setting '{}' must be \"ask\" or \"opt_out\"", key)};
        }
        opt_out[static_cast<std::size_t>(purpose)] = rule == "opt_out";
    }
    return opt_out;
}

Consent::Answers read_answers(App& app) {
    const core::Result<std::vector<std::byte>> kept = app.files().read(Consent::k_answers_path);
    if (!kept.has_value()) {
        Consent::Answers answers{};
        if (kept.error().code != core::ErrorCode::NotFound) {
            // They may hold a refusal, so nothing is allowed until they can be read.
            DREAM_LOG_WARNING("The kept consent can't be read, so nothing is allowed this time: {}",
                              kept.error().message);
            answers.fill(Consent::Answer::Denied);
        }
        return answers;
    }
    return Consent::parse(std::string_view(reinterpret_cast<const char*>(kept.value().data()),
                                           kept.value().size()));
}

bool allows(Consent::Answer answer, bool opt_out) {
    return answer == Consent::Answer::Granted || (answer == Consent::Answer::Unasked && opt_out);
}

} // namespace

Consent::Answers Consent::parse(std::string_view text) {
    Answers answers{};
    const core::Result<core::Config> config = core::Config::parse(text);
    if (!config.has_value()) {
        DREAM_LOG_WARNING("Ignoring the kept consent: {}", config.error().message);
        return answers;
    }
    for (const Purpose purpose : consent::k_purposes) {
        const std::optional<std::string_view> answer =
            config.value().get_string(to_string(purpose));
        if (answer == "granted") {
            answers[static_cast<std::size_t>(purpose)] = Answer::Granted;
        } else if (answer == "denied") {
            answers[static_cast<std::size_t>(purpose)] = Answer::Denied;
        }
    }
    return answers;
}

std::string Consent::format(const Answers& answers) {
    std::string text = "# What the player agreed to about their data (ADR 0108).\n";
    for (const Purpose purpose : consent::k_purposes) {
        const Answer answer = answers[static_cast<std::size_t>(purpose)];
        if (answer != Answer::Unasked) {
            text += std::format("{} = \"{}\"\n", to_string(purpose),
                                answer == Answer::Granted ? "granted" : "denied");
        }
    }
    return text;
}

bool Consent::allowed_at_start(App& app, Purpose purpose) {
    const core::Result<OptOut> opt_out = read_rules(app.config());
    if (!opt_out.has_value()) {
        DREAM_LOG_WARNING("{}", opt_out.error().message);
        return false;
    }
    const auto index = static_cast<std::size_t>(purpose);
    return allows(read_answers(app)[index], opt_out.value()[index]);
}

core::Result<void> Consent::initialize(App& app) {
    if (!app.has_module<consent::ConsentService>()) {
        return initialize(app, nullptr);
    }
    core::Result<std::unique_ptr<consent::ConsentService>> service =
        app.create_module<consent::ConsentService>();
    if (!service.has_value()) {
        return service.error();
    }
    return initialize(app, std::move(service).value());
}

core::Result<void> Consent::initialize(App& app, std::unique_ptr<consent::ConsentService> service) {
    const core::Result<OptOut> opt_out = read_rules(app.config());
    if (!opt_out.has_value()) {
        return opt_out.error();
    }
    if (service != nullptr) {
        if (const core::Result<void> started = service->start(app.files().user_files());
            !started.has_value()) {
            return started;
        }
    }
    m_app = &app;
    m_service = std::move(service);
    m_opt_out = opt_out.value();
    m_answers = read_answers(app);
    return {};
}

void Consent::update() {
    if (m_service == nullptr) {
        return;
    }
    m_events.clear();
    m_service->poll(m_events);
    for (const consent::Event& event : m_events) {
        if (event.kind == consent::EventKind::Answered) {
            keep(event.purpose, event.granted);
        } else {
            DREAM_LOG_WARNING("The consent form couldn't be shown: {}", event.message);
        }
    }
}

bool Consent::allowed(Purpose purpose) const {
    return allows(answer(purpose), m_opt_out[static_cast<std::size_t>(purpose)]);
}

bool Consent::uses(Purpose purpose) const {
    if (m_app == nullptr) {
        return false;
    }
    switch (purpose) {
    case Purpose::Analytics:
        return m_app->uses_module<analytics::AnalyticsBackend>();
    case Purpose::CrashReports:
        return m_app->uses_module<crash_upload::CrashUploader>();
    case Purpose::PersonalizedAds:
        return m_app->uses_module<ads::AdService>();
    }
    return false;
}

bool Consent::needs_asking() const {
    return std::ranges::any_of(consent::k_purposes, [this](Purpose purpose) {
        return uses(purpose) && answer(purpose) == Answer::Unasked && !covered(purpose);
    });
}

void Consent::set(Purpose purpose, bool granted) {
    if (covered(purpose)) {
        m_service->review();
        return;
    }
    keep(purpose, granted);
}

void Consent::request() {
    if (m_service != nullptr) {
        m_service->request();
    }
}

void Consent::keep(Purpose purpose, bool granted) {
    Answer& kept = m_answers[static_cast<std::size_t>(purpose)];
    const Answer given = granted ? Answer::Granted : Answer::Denied;
    if (m_app == nullptr || kept == given) {
        return;
    }
    kept = given;
    DREAM_LOG_INFO("Consent: {} {}", to_string(purpose), granted ? "granted" : "denied");
    const std::string text = format(m_answers);
    if (const core::Result<void> written =
            m_app->files().write(k_answers_path, std::as_bytes(std::span(text)));
        !written.has_value()) {
        DREAM_LOG_WARNING("Could not keep the player's consent: {}", written.error().message);
    }
    m_app->events().publish(ConsentChanged{.purpose = purpose, .allowed = granted});
}

} // namespace dream::runtime
