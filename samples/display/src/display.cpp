// Display modes and vsync (ADR 0099). The sample measures its frame rate with vsync on and off,
// then, where the platform has display modes, puts its window borderless, full screen at the
// screen's largest resolution, and back in a 1280x720 window, and prints the surface's size in
// each. It ends as it started, so the next run's saved settings are the project's again. Nothing
// is drawn but a cleared screen.

#include "dream/runtime/display.h"
#include "dream/core/log.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/app.h"
#include "dream/runtime/game.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <vector>

using namespace dream;
using platform::DisplayMode;

namespace {

runtime::DisplaySettings with_vsync(runtime::DisplaySettings settings, bool enabled) {
    settings.vsync = enabled;
    return settings;
}

class DisplayGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        m_frames_per_step = app.config().get_int("display_sample.frames_per_step").value_or(90);
        if (const core::Result<void> started = m_display.initialize(app); !started.has_value()) {
            return started;
        }
        m_start = m_display.settings();
        const std::vector<platform::Resolution> resolutions = m_display.resolutions();
        m_report = std::format("display: modes={} resolutions={}",
                               m_display.supports_modes() ? "yes" : "no", resolutions.size());

        // Each step changes the settings, then, after half its frames for the change to settle,
        // measures the rest.
        m_steps.push_back({"vsync_on", with_vsync(m_start, true)});
        m_steps.push_back({"vsync_off", with_vsync(m_start, false)});
        if (m_display.supports_modes()) {
            m_steps.push_back(
                {"borderless", runtime::DisplaySettings{.mode = DisplayMode::Borderless}});
            if (!resolutions.empty()) {
                m_steps.push_back(
                    {"fullscreen", runtime::DisplaySettings{.mode = DisplayMode::Fullscreen,
                                                            .width = resolutions.front().width,
                                                            .height = resolutions.front().height}});
            }
            m_steps.push_back({"windowed", runtime::DisplaySettings{.mode = DisplayMode::Windowed,
                                                                    .width = 1280,
                                                                    .height = 720}});
        }
        return begin_step();
    }

    void on_update(runtime::App& app, const core::FrameTime& /*time*/) override {
        ++m_frame;
        if (m_frame == m_frames_per_step / 2) {
            m_measure_start = Clock::now();
        }
        if (m_frame < m_frames_per_step) {
            return;
        }
        const double seconds =
            std::chrono::duration<double>(Clock::now() - m_measure_start).count();
        const double fps = static_cast<double>(m_frames_per_step - m_frames_per_step / 2) / seconds;
        const Step& step = m_steps[m_step];
        const platform::SurfaceSize size = app.surface_size();
        if (step.name.starts_with("vsync")) {
            // Rounded to tens: the exact rate depends on the machine.
            m_report += std::format(" {}_fps={}", step.name,
                                    static_cast<int>(std::lround(fps / 10.0)) * 10);
            if (step.name == "vsync_off") {
                m_report +=
                    std::format(" vsync_off_works={}", m_display.vsync_off_works() ? "yes" : "no");
            }
        } else {
            m_report += std::format(" {}={}x{}", step.name, size.width, size.height);
        }
        DREAM_LOG_INFO("{}: {:.0f} frames a second, surface {}x{}", step.name, fps, size.width,
                       size.height);
        ++m_step;
        if (m_step == m_steps.size() || !begin_step().has_value()) {
            // Back to how it started, saved for the next run.
            if (const core::Result<void> restored = m_display.apply(m_start);
                !restored.has_value()) {
                DREAM_LOG_WARNING("{}", restored.error().message);
            }
            app.request_quit();
        }
    }

    void on_render(runtime::App& /*app*/, rhi::CommandList& commands) override {
        commands.begin_render_pass(rhi::ClearColor{0.05f, 0.06f, 0.09f, 1.0f});
        commands.end_render_pass();
    }

    void on_stop(runtime::App& /*app*/) override {
        DREAM_LOG_INFO("{}", m_report);
        std::puts(m_report.c_str());
    }

private:
    using Clock = std::chrono::steady_clock;

    struct Step {
        std::string name;
        runtime::DisplaySettings settings;
    };

    core::Result<void> begin_step() {
        m_frame = 0;
        const Step& step = m_steps[m_step];
        if (const core::Result<void> applied = m_display.apply(step.settings);
            !applied.has_value()) {
            m_report += std::format(" {}=failed", step.name);
            DREAM_LOG_WARNING("{}: {}", step.name, applied.error().message);
            return applied;
        }
        return {};
    }

    runtime::Display m_display;
    runtime::DisplaySettings m_start;
    std::vector<Step> m_steps;
    std::size_t m_step = 0;
    std::int64_t m_frames_per_step = 90;
    std::int64_t m_frame = 0;
    Clock::time_point m_measure_start = Clock::now();
    std::string m_report;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<DisplayGame>();
}
