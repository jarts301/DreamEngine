#include "dream/runtime/analytics.h"

#include "dream/core/json_text.h"
#include "dream/core/log.h"
#include "dream/core/version.h"
#include "dream/runtime/app.h"
#include "dream/runtime/consent.h"
#include "dream/runtime/program.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <iterator>
#include <span>
#include <utility>

namespace dream::runtime {
namespace {

// The id an earlier run made for this player, or empty.
std::string read_player(App& app) {
    const core::Result<std::string> kept =
        app.files().user_files().read(Analytics::k_player_path.substr(6));
    if (!kept.has_value()) {
        return {};
    }
    const core::Result<core::Config> config = core::Config::parse(kept.value());
    return config.has_value() ? std::string(config.value().get_string("player").value_or(""))
                              : std::string{};
}

void write_player(App& app, std::string_view player) {
    std::string text = "# Tells players apart in the game's analytics (ADR 0108). Random, and\n"
                       "# empty unless the player agreed to them.\n";
    text += std::format("player = \"{}\"\n", player);
    if (const core::Result<void> written =
            app.files().write(Analytics::k_player_path, std::as_bytes(std::span(text)));
        !written.has_value()) {
        DREAM_LOG_WARNING("Could not keep the analytics' id: {}", written.error().message);
    }
}

} // namespace

core::Result<Analytics::Settings> Analytics::read_settings(const core::Config& config) {
    Settings settings;
    if (config.contains("analytics.send_seconds")) {
        const std::optional<double> seconds = config.get_float("analytics.send_seconds");
        if (!seconds.has_value() || *seconds < 0.0 || *seconds > 86400.0) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'analytics.send_seconds' must be from 0 to 86400"};
        }
        settings.send_seconds = *seconds;
    }
    for (const auto& [key, field] : {std::pair{"analytics.batch", &settings.batch},
                                     std::pair{"analytics.keep", &settings.keep}}) {
        if (config.contains(key)) {
            const std::optional<std::int64_t> count = config.get_int(key);
            if (!count.has_value() || *count < 1 || *count > 10000) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("Setting '{}' must be from 1 to 10000", key)};
            }
            *field = static_cast<std::size_t>(*count);
        }
    }
    return settings;
}

Analytics::~Analytics() {
    wait();
    // What is left goes out now, unless the last batch met no network.
    while (m_recording && !m_failed && !m_waiting.empty()) {
        send();
        wait();
    }
}

core::Result<void> Analytics::initialize(App& app, const Consent& consent) {
    if (!app.has_module<analytics::AnalyticsBackend>()) {
        DREAM_LOG_INFO("The project lists no analytics module, so no events are recorded");
        return {};
    }
    core::Result<std::unique_ptr<analytics::AnalyticsBackend>> backend =
        app.create_module<analytics::AnalyticsBackend>();
    if (!backend.has_value()) {
        return backend.error();
    }
    return initialize(app, consent, std::move(backend).value());
}

core::Result<void> Analytics::initialize(App& app, const Consent& consent,
                                         std::unique_ptr<analytics::AnalyticsBackend> backend) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Analytics need a backend"};
    }
    const core::Result<Settings> settings = read_settings(app.config());
    if (!settings.has_value()) {
        return settings.error();
    }
    m_app = &app;
    m_settings = settings.value();
    m_backend = std::move(backend);
    if (!m_backend->available()) {
        return {};
    }
    const core::Version version = core::engine_version();
    m_context = analytics::Context{
        .application = std::string(app.config().get_string("app.title").value_or("Dream Engine")),
        .application_version = std::string(game_version()),
        .platform = std::string(app.platform_name()),
        .engine_version = std::format("{}.{}.{}", version.major_number, version.minor_number,
                                      version.patch_number),
        .player = {},
        .session = core::random_id()};
    m_last_sent = core::now();
    set_recording(consent.allowed(consent::Purpose::Analytics));
    m_consent_changed =
        app.events().subscribe<ConsentChanged>([this](const ConsentChanged& change) {
            if (change.purpose == consent::Purpose::Analytics) {
                set_recording(change.allowed);
            }
        });
    // A phone may end the game while it is in the background, and no frames run there.
    m_paused =
        app.events().subscribe<platform::AppPaused>([this](const platform::AppPaused&) {
            flush();
            update();
        });
    return {};
}

void Analytics::set_recording(bool recording) {
    m_recording = recording;
    if (recording) {
        if (!m_context.player.empty()) {
            return;
        }
        m_context.player = read_player(*m_app);
        if (m_context.player.empty()) {
            m_context.player = core::random_id();
            write_player(*m_app, m_context.player);
        }
        return;
    }
    // Nothing more is sent, and a player who agrees again later is another one. A batch on its way
    // has its own copy of the id.
    m_waiting.clear();
    m_context.player.clear();
    if (!read_player(*m_app).empty()) {
        write_player(*m_app, "");
    }
}

void Analytics::record(std::string_view name, std::vector<analytics::Property> properties) {
    if (!m_recording) {
        return;
    }
    if (m_waiting.size() >= m_settings.keep) {
        m_waiting.erase(m_waiting.begin());
    }
    m_waiting.push_back(analytics::Event{
        .name = std::string(name),
        .properties = std::move(properties),
        .unix_milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count()});
}

void Analytics::update() {
    if (m_thread.joinable()) {
        if (!m_done) {
            return;
        }
        wait();
    }
    if (m_waiting.empty()) {
        m_flush = false;
        return;
    }
    const double elapsed = std::chrono::duration<double>(core::now() - m_last_sent).count();
    const bool full = m_waiting.size() >= m_settings.batch;
    if (elapsed >= m_settings.send_seconds || m_flush || (full && !m_failed)) {
        send();
    }
}

void Analytics::send() {
    const std::size_t count = std::min(m_waiting.size(), m_settings.batch);
    const auto end = m_waiting.begin() + static_cast<std::ptrdiff_t>(count);
    m_batch.assign(std::make_move_iterator(m_waiting.begin()), std::make_move_iterator(end));
    m_waiting.erase(m_waiting.begin(), end);
    if (m_waiting.empty()) {
        m_flush = false;
    }
    m_last_sent = core::now();
    m_batch_player = m_context.player;
    m_result.reset();
    m_done = false;
    m_thread = std::thread([this, context = m_context] {
        const core::Result<void> delivered =
            m_backend->deliver(m_batch, context, [this](const platform::HttpRequest& request) {
                return m_app->platform().post_http(request);
            });
        if (!delivered.has_value()) {
            m_result = delivered.error();
        }
        m_done = true;
    });
}

void Analytics::wait() {
    if (!m_thread.joinable()) {
        return;
    }
    m_thread.join();
    m_failed = false;
    if (!m_result.has_value()) {
        m_sent += m_batch.size();
    } else if (m_result->code != core::ErrorCode::IoError) {
        DREAM_LOG_WARNING("{} analytics events were refused, and dropped: {}", m_batch.size(),
                          m_result->message);
    } else {
        DREAM_LOG_WARNING("Analytics weren't sent, and will be tried again: {}",
                          m_result->message);
        m_failed = true;
        m_flush = false;
        // Back in front, unless the player changed their mind meanwhile.
        if (m_recording && m_batch_player == m_context.player) {
            m_waiting.insert(m_waiting.begin(), std::make_move_iterator(m_batch.begin()),
                             std::make_move_iterator(m_batch.end()));
            if (m_waiting.size() > m_settings.keep) {
                m_waiting.erase(m_waiting.begin(),
                                m_waiting.end() - static_cast<std::ptrdiff_t>(m_settings.keep));
            }
        }
    }
    m_batch.clear();
}

} // namespace dream::runtime
