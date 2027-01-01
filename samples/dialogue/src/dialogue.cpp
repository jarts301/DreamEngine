// A conversation (docs/guides/dialogue.md): a keeper speaks, the player answers, and what is said
// lights the lamp beside them. The story is in assets/dialogue/keeper.ink, written in Ink, which the
// build compiles. The game shows its lines in the player's language, and lends it one function.
//
// Controls: Space, a click or south goes on, or begins again once it is over; the arrow keys and
// Enter, the mouse or the gamepad choose, and so do 1 to 4. L changes the language, S keeps how far
// the story is and B goes back to there. Escape or select quits.

#include "dream/core/log.h"
#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/conversation.h"
#include "dream/runtime/game.h"
#include "dream/runtime/localization.h"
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
#include <vector>

using namespace dream;

namespace {

constexpr std::array<std::string_view, 4> k_choices{"choice0", "choice1", "choice2", "choice3"};
constexpr float k_lamp_light = 2.5f;
constexpr float k_lamp_size = 0.16f;

class DialogueGame final : public runtime::Game {
public:
    core::Result<void> on_start(runtime::App& app) override {
        if (auto ready = m_renderer.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_animation.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_interface.initialize(app, m_renderer); !ready.has_value()) {
            return ready;
        }
        if (auto ready = m_text.initialize(app); !ready.has_value()) {
            return ready;
        }
        if (auto ready = load_interface(app); !ready.has_value()) {
            return ready;
        }
        auto world = app.scenes().load("assets:/scenes/lamp.toml");
        if (!world.has_value()) {
            return world.error();
        }
        m_world = std::move(world).value();

        if (auto ready = m_talk.initialize(app, &m_text); !ready.has_value()) {
            return ready;
        }
        if (auto opened = m_talk.open("assets:/dialogue/keeper.ink"); !opened.has_value()) {
            return opened;
        }
        m_talk.set_function("light_lamp", [this](std::span<const dialogue::Value> arguments) {
            const bool* const on = arguments.empty() ? nullptr : std::get_if<bool>(&arguments[0]);
            light_lamp(on != nullptr && *on);
            return dialogue::Value{true};
        });

        const core::Config& config = app.config();
        m_quit_after_frames = config.get_int("demo.quit_after_frames").value_or(0);
        // Checks compare a picture: as far as these choices lead, and no further.
        const auto answers = config.get_float_list("demo.answers");
        m_held = answers.has_value();
        if (m_held) {
            m_talk.set_options({.letters_per_second = 0.0f});
        }
        if (auto started = m_talk.start("keeper"); !started.has_value()) {
            return started;
        }
        if (m_held) {
            go_to_choices();
            for (const double answer : *answers) {
                m_talk.choose(static_cast<std::size_t>(answer));
                go_to_choices();
            }
        }
        show();
        return {};
    }

    void on_update(runtime::App& app, const core::FrameTime& time) override {
        ++m_frames;
        const auto seconds = static_cast<float>(time.delta_seconds);
        // Publishes the clicks on the choices.
        m_interface.update(app, seconds);
        if (!m_held) {
            play(app);
            m_talk.update(seconds);
            m_animation.update(*m_world, seconds);
            show();
        }
        m_world->update_transforms();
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
            std::format("frames={} speaker={} choices={} lit={} met={}", m_frames,
                        m_talk.line().speaker, m_talk.choices().size(),
                        m_talk.is_set("lit") ? 1 : 0, m_talk.get("coins").has_value() ? 1 : 0);
        DREAM_LOG_INFO("{}", report);
        std::puts(report.c_str());
    }

private:
    core::Result<void> load_interface(runtime::App& app) {
        ui::GameUi& ui = m_interface.ui();
        for (const char* font :
             {"assets:/fonts/LatoLatin-Regular.ttf", "assets:/fonts/LatoLatin-Bold.ttf"}) {
            if (auto loaded = ui.load_font(font); !loaded.has_value()) {
                return loaded;
            }
        }
        const auto document = ui.load_document("assets:/ui/dialogue.rml");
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
                        m_chose = m_talk.choose(index) || m_chose;
                    }
                }
            });
        return {};
    }

    void play(const runtime::App& app) {
        const runtime::InputActions& input = app.input();
        constexpr std::array<std::string_view, 4> numbers{"first", "second", "third", "fourth"};
        for (std::size_t index = 0; index < numbers.size(); ++index) {
            if (input.was_pressed(numbers[index])) {
                m_chose = m_talk.choose(index) || m_chose;
            }
        }
        // The press that chose doesn't go past the line it led to.
        if (input.was_pressed("go_on") && !m_chose) {
            if (m_talk.is_talking()) {
                m_talk.advance();
            } else if (auto started = m_talk.start("keeper"); !started.has_value()) {
                DREAM_LOG_ERROR("{}", started.error().message);
            }
        }
        m_chose = false;
        if (input.was_pressed("language")) {
            const bool english = m_text.language() == "en";
            if (auto set = m_text.set_language(english ? "es" : "en"); !set.has_value()) {
                DREAM_LOG_ERROR("{}", set.error().message);
            }
        }
        if (input.was_pressed("keep")) {
            if (auto saved = m_talk.save(); saved.has_value()) {
                m_saved = std::move(saved).value();
            } else {
                DREAM_LOG_INFO("{}", saved.error().message);
            }
        }
        if (input.was_pressed("back") && !m_saved.empty()) {
            if (auto loaded = m_talk.load(m_saved); !loaded.has_value()) {
                DREAM_LOG_ERROR("{}", loaded.error().message);
            }
            light_lamp(m_talk.is_set("lit"));
        }
    }

    void go_to_choices() {
        while (m_talk.is_talking() && m_talk.choices().empty()) {
            m_talk.advance();
        }
    }

    void light_lamp(bool on) {
        runtime::Registry& registry = m_world->registry();
        const runtime::Entity lamp = m_world->find("lamp");
        registry.get<runtime::PointLight>(lamp).intensity = on ? k_lamp_light : 0.0f;
        // The model glows by itself, so it goes too.
        const float size = on ? k_lamp_size : 0.001f;
        registry.get<runtime::Transform>(lamp).scale = {size, size, size};
    }

    // Puts what is said on the screen, where it has changed.
    void show() {
        set_class("box", "silent", !m_talk.is_talking());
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
    runtime::UserInterface m_interface;
    runtime::Localization m_text;
    runtime::Conversation m_talk;
    std::unique_ptr<runtime::World> m_world;
    ui::DocumentHandle m_document;
    runtime::Subscription m_clicks;
    std::vector<std::byte> m_saved;
    bool m_chose = false;
    bool m_held = false;
    std::int64_t m_frames = 0;
    std::int64_t m_quit_after_frames = 0;
};

} // namespace

std::unique_ptr<runtime::Game> runtime::create_game() {
    return std::make_unique<DialogueGame>();
}
