// A cinematic (docs/guides/cinematics.md): a visitor walks up to a keeper at night, they talk, and
// the keeper lights a lamp. What happens when is in assets/cinematics/meeting.cine.toml. The game
// starts it, shows its lines, and uses its values to darken the screen and draw bars.
//
// Controls: P or north plays it again, and K or start skips to its next answer or its end. Space, a
// click or south goes past a line; the arrow keys and Enter, the mouse, the gamepad or 1 and 2
// answer. Escape or select quits. Change the .cine.toml file while it plays, and it begins again.

#include "dream/runtime/cinematics.h"
#include "dream/core/log.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/conversation.h"
#include "dream/runtime/game.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/ui.h"
#include "dream/runtime/world.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

using namespace dream;

namespace {

constexpr const char* k_cinematic = "assets:/cinematics/meeting.cine.toml";
constexpr std::array<std::string_view, 2> k_choices{"choice0", "choice1"};
constexpr float k_lamp_size = 0.16f;
// A check's steps, in seconds.
constexpr float k_step = 1.0f / 60.0f;

class CinematicsGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_audio.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.initialize(app, m_renderer); !ready.has_value()) {
            return ready;
        }
        if (auto ready = load_interface(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_talk.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto opened = m_talk.open("assets:/dialogue/keeper.ink"); !opened.has_value()) {
            return opened;
        }
        if (auto ready = m_cinematics.initialize(app, {.audio = &m_audio, .conversation = &m_talk});
            !ready.has_value()) {
            return ready;
        }
        if (auto ready = begin(app); !ready.has_value()) {
            return ready;
        }

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        // Checks compare a picture: play up to this moment, and no further.
        const auto hold = config.get_float("demo.time");
        m_held = hold.has_value();
        if (m_held) {
            m_talk.set_options({.letters_per_second = 0.0f});
            while (m_cinematics.is_playing() && m_cinematics.time() < static_cast<float>(*hold)) {
                const float before = m_cinematics.time();
                step(k_step);
                if (m_cinematics.time() == before && !m_talk.choose(0)) {
                    m_talk.advance(); // It waits for the player.
                }
            }
        }
        show();
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto seconds = static_cast<float>(time.delta_seconds);
        // Publishes the clicks on the answers.
        m_interface.update(app, seconds);
        if (!m_held) {
            read_input(app);
            m_talk.update(seconds);
            step(seconds);
            show();
        }
        m_world->update_transforms();
        m_audio.update(m_world.get(), seconds);
        if (app.input().was_pressed("quit") ||
            (m_quit_after_frames > 0 && m_frames >= m_quit_after_frames)) {
            app.request_quit();
        }
    }

    void on_render(runtime::App& app, rhi::CommandList& commands) override {
        m_renderer.render(*m_world, commands, app.surface_size(),
                          rhi::ClearColor{0.02f, 0.03f, 0.05f, 1.0f});
    }

    void on_stop(runtime::App& /*app*/) override {
        const std::string report =
            std::format("frames={} playing={} time={:.1f} speaker={} lamp={}", m_frames,
                        m_cinematics.is_playing() ? 1 : 0, m_cinematics.time(),
                        m_talk.line().speaker, m_lamp_lit ? 1 : 0);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    // The scene as it is at first, and the cinematic from its start.
    core::Result<void> begin(runtime::App& app) {
        auto world = app.scenes().load("assets:/scenes/night.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();
        m_world->update_transforms();
        m_lamp_lit = false;
        m_talk.stop();
        return m_cinematics.play(k_cinematic);
    }

    core::Result<void> load_interface(runtime::App& app) {
        ui::GameUi& ui = m_interface.ui();
        for (const char* font :
             {"assets:/fonts/LatoLatin-Regular.ttf", "assets:/fonts/LatoLatin-Bold.ttf"}) {
            if (auto loaded = ui.load_font(font); !loaded.has_value()) {
                return loaded;
            }
        }
        const auto document = ui.load_document("assets:/ui/cinematic.rml");
        if (!document.has_value()) {
            return document.error();
        }
        m_document = document.value();
        ui.show(m_document);
        m_clicks = app.events().subscribe<runtime::UiEventPublished>(
            [this](const runtime::UiEventPublished& published) {
                for (std::size_t index = 0; index < k_choices.size(); ++index) {
                    if (published.event.kind == ui::UiEvent::Kind::Click &&
                        published.event.element_id == k_choices[index]) {
                        m_answered = m_talk.choose(index) || m_answered;
                    }
                }
            });
        return {};
    }

    void read_input(runtime::App& app) {
        const runtime::InputActions& input = app.input();
        constexpr std::array<std::string_view, 2> numbers{"first", "second"};
        for (std::size_t index = 0; index < numbers.size(); ++index) {
            if (input.was_pressed(numbers[index])) {
                m_answered = m_talk.choose(index) || m_answered;
            }
        }
        // The press that answered doesn't go past the line it led to.
        if (input.was_pressed("go_on") && !m_answered) {
            m_talk.advance();
        }
        m_answered = false;
        if (input.was_pressed("skip")) {
            m_cinematics.skip();
        }
        if (input.was_pressed("play")) {
            if (auto begun = begin(app); !begun.has_value()) {
                DREAM_LOG_ERROR("{}", begun.error().message);
            }
        }
    }

    void step(float seconds) {
        m_cinematics.update(*m_world, seconds);
        for (const std::string& event : m_cinematics.events()) {
            if (event == "lamp_is_lit") {
                m_lamp_lit = true;
                // The lamp's model glows by itself, so it isn't seen until now.
                m_world->registry().get<runtime::Transform>(m_world->find("lamp")).scale = {
                    k_lamp_size, k_lamp_size, k_lamp_size};
            }
        }
        m_animation.update(*m_world, seconds);
    }

    // Puts what is said on the screen, and the black and the bars over the picture.
    void show() {
        ui::GameUi& ui = m_interface.ui();
        ui.set_opacity(m_document, "black", m_cinematics.value("black"));
        ui.set_opacity(m_document, "bars", m_cinematics.value("bars"));
        set_class("said", "silent", !m_talk.is_talking());
        set_text("speaker", m_talk.line().speaker);
        set_text("text", m_talk.shown());
        const std::span<const runtime::Said> choices = m_talk.choices();
        for (std::size_t index = 0; index < k_choices.size(); ++index) {
            const bool offered = index < choices.size();
            set_text(k_choices[index], offered ? std::string_view(choices[index].text) : "");
            set_class(k_choices[index], "offered", offered);
        }
    }
    void set_text(std::string_view element, std::string_view text) {
        if (auto set = m_interface.ui().set_text(m_document, element, text); !set.has_value()) {
            DREAM_LOG_ERROR("{}", set.error().message);
        }
    }
    void set_class(std::string_view element, std::string_view name, bool on) {
        if (auto set = m_interface.ui().set_class(m_document, element, name, on);
            !set.has_value()) {
            DREAM_LOG_ERROR("{}", set.error().message);
        }
    }

    runtime::Renderer m_renderer;
    runtime::Animation m_animation;
    runtime::Audio m_audio;
    runtime::UserInterface m_interface;
    runtime::Conversation m_talk;
    runtime::Cinematics m_cinematics;
    std::unique_ptr<runtime::World> m_world;
    ui::DocumentHandle m_document;
    runtime::Subscription m_clicks;
    bool m_lamp_lit = false;
    bool m_answered = false;
    bool m_held = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<CinematicsGame>();
}
