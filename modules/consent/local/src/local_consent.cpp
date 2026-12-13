// A consent form played without showing one (ADR 0108), to build and test a game before it has
// Apple's tracking prompt or an ad network's form:
//
//     [consent.local]
//     purposes = ["personalized_ads"]   # What its form asks about; this if unset.
//     answer = "granted"                # Or "denied": the player's first answer, "granted" if
//                                       # unset.
//     fail = false                      # The form can't be shown, as without a network.
//
// The answer arrives at the poll after request, and is kept in user:/consent_local.txt, as a system
// keeps its own. Reviewing it gives the other answer, as a player who changes their mind would.

#include "dream/consent/consent.h"
#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace consent;

constexpr std::string_view k_file = "consent_local.txt";

class LocalConsent final : public ConsentService {
public:
    LocalConsent(std::vector<Purpose> purposes, bool granted, bool fail)
        : m_purposes(std::move(purposes)), m_granted(granted), m_fail(fail) {}

    bool covers(Purpose purpose) const override {
        return std::ranges::find(m_purposes, purpose) != m_purposes.end();
    }

    core::Result<void> start(const core::UserFiles& files) override {
        m_files = files;
        if (m_files.read) {
            const core::Result<std::string> kept = m_files.read(k_file);
            if (kept.has_value()) {
                m_granted = kept.value() == "granted";
            }
        }
        return {};
    }

    void request() override {
        answer();
    }

    void review() override {
        if (!m_fail) {
            m_granted = !m_granted;
        }
        answer();
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    void answer() {
        if (m_fail) {
            m_events.push_back(Event{.kind = EventKind::Failed,
                                     .message = "No form, as [consent.local] fail asks"});
            return;
        }
        if (m_files.write) {
            if (const core::Result<void> kept =
                    m_files.write(k_file, m_granted ? "granted" : "denied");
                !kept.has_value()) {
                DREAM_LOG_WARNING("Could not keep the consent form's answer: {}",
                                  kept.error().message);
            }
        }
        for (const Purpose purpose : m_purposes) {
            m_events.push_back(Event{
                .kind = EventKind::Answered, .purpose = purpose, .granted = m_granted});
        }
    }

    std::vector<Purpose> m_purposes;
    bool m_granted = true;
    bool m_fail = false;
    core::UserFiles m_files;
    std::vector<Event> m_events;
};

core::Result<std::unique_ptr<ConsentService>> create(const core::Config& config) {
    const auto invalid = [](std::string_view setting, std::string_view what) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("Setting 'consent.local.{}' must be {}", setting, what)};
    };
    std::vector<Purpose> purposes{Purpose::PersonalizedAds};
    if (config.contains("consent.local.purposes")) {
        const std::optional<std::span<const std::string>> names =
            config.get_string_list("consent.local.purposes");
        if (!names.has_value()) {
            return invalid("purposes", "a list of purposes");
        }
        purposes.clear();
        for (const std::string& name : *names) {
            const auto found = std::ranges::find_if(
                k_purposes, [&](Purpose purpose) { return to_string(purpose) == name; });
            if (found == k_purposes.end()) {
                return invalid("purposes",
                               "of \"analytics\", \"crash_reports\" and \"personalized_ads\"");
            }
            purposes.push_back(*found);
        }
    }
    bool granted = true;
    if (config.contains("consent.local.answer")) {
        const std::optional<std::string_view> answer = config.get_string("consent.local.answer");
        if (answer != "granted" && answer != "denied") {
            return invalid("answer", "\"granted\" or \"denied\"");
        }
        granted = answer == "granted";
    }
    bool fail = false;
    if (config.contains("consent.local.fail")) {
        const std::optional<bool> value = config.get_bool("consent.local.fail");
        if (!value.has_value()) {
            return invalid("fail", "true or false");
        }
        fail = *value;
    }
    return std::unique_ptr<ConsentService>{
        std::make_unique<LocalConsent>(std::move(purposes), granted, fail)};
}

} // namespace

[[nodiscard]] core::Result<void> register_consent_local(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<ConsentService>{.name = "local", .create = &create});
}

} // namespace dream::modules
