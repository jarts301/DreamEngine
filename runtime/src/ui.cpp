#include "dream/runtime/ui.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"
#include "dream/runtime/input_actions.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <type_traits>
#include <utility>

namespace dream::runtime {
namespace {

// Subscribes `forward` to every platform event an interface reacts to. Pointer positions are moved
// into the safe area's coordinates, which `origin` points to.
template <typename Forward>
std::vector<Subscription> subscribe_input(EventBus& events, const core::Vec2* origin,
                                          Forward forward) {
    std::vector<Subscription> subscriptions;
    const auto add = [&]<typename Event>() {
        subscriptions.push_back(
            events.subscribe<Event>([forward, origin](const Event& event) {
                if constexpr (std::is_same_v<Event, platform::PointerMoved>) {
                    forward(platform::Event{
                        platform::PointerMoved{event.x - origin->x, event.y - origin->y}});
                } else {
                    (void)origin;
                    forward(platform::Event{event});
                }
            }));
    };
    add.template operator()<platform::PointerMoved>();
    add.template operator()<platform::PointerButtonChanged>();
    add.template operator()<platform::PointerWheel>();
    add.template operator()<platform::KeyChanged>();
    add.template operator()<platform::TextEntered>();
    add.template operator()<platform::AppPaused>();
    add.template operator()<platform::AppResumed>();
    return subscriptions;
}

// Interfaces are laid out in the safe area, and `origin` is set to its corner. The margins are
// the rest of the surface around it.
ui::FrameInfo frame_info(App& app, float delta_seconds, core::Vec2& origin) {
    const platform::SurfaceRect area = app.safe_area();
    const platform::SurfaceSize surface = app.surface_size();
    origin = core::Vec2{static_cast<float>(area.x), static_cast<float>(area.y)};
    const auto past = [](std::int64_t whole, std::int64_t end) {
        return static_cast<float>(std::max<std::int64_t>(whole - end, 0));
    };
    return ui::FrameInfo{
        .size = platform::SurfaceSize{area.width, area.height},
        .margins =
            ui::Margins{
                .left = static_cast<float>(std::max(area.x, 0)),
                .top = static_cast<float>(std::max(area.y, 0)),
                .right = past(surface.width, std::int64_t{area.x} + area.width),
                .bottom = past(surface.height, std::int64_t{area.y} + area.height),
            },
        .delta_seconds = delta_seconds,
        .display_scale = app.display_scale(),
    };
}

} // namespace

// --- DebugOverlay -------------------------------------------------------------------------------

DebugOverlay::~DebugOverlay() {
    m_subscriptions.clear();
    if (m_renderer != nullptr) {
        m_renderer->clear_ui_layer(UiLayer::Debug);
    }
}

core::Result<void> DebugOverlay::initialize(App& app, Renderer& renderer) {
    core::Result<std::unique_ptr<debug_ui::DebugUi>> backend =
        app.create_module<debug_ui::DebugUi>();
    if (!backend.has_value()) {
        return backend.error();
    }
    return initialize(app, renderer, std::move(backend).value());
}

core::Result<void> DebugOverlay::initialize(App& app, Renderer& renderer,
                                            std::unique_ptr<debug_ui::DebugUi> backend) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "DebugOverlay needs a backend"};
    }
    if (core::Result<void> ready = backend->initialize(renderer.ui_host()); !ready.has_value()) {
        return ready;
    }
    m_backend = std::move(backend);
    m_renderer = &renderer;
    m_app = &app;
    m_subscriptions = subscribe_input(app.events(), &m_origin, [this](const platform::Event& event) {
        if (m_visible) {
            m_backend->handle_event(event);
        }
    });
    return {};
}

debug_ui::DebugUi& DebugOverlay::begin_frame(App& app, float delta_seconds) {
    m_renderer->release_ui_textures();
    m_backend->begin_frame(frame_info(app, delta_seconds, m_origin));
    return *m_backend;
}

void DebugOverlay::end_frame() {
    const ui::DrawList& list = m_backend->end_frame();
    if (m_visible) {
        m_renderer->set_ui_layer(UiLayer::Debug, list, m_origin);
    } else {
        m_renderer->clear_ui_layer(UiLayer::Debug);
    }
    // Typed text reaches the tools only while a field of theirs is being typed in.
    if (const bool wants_text = m_visible && m_backend->wants_text(); wants_text != m_text_input) {
        m_text_input = wants_text;
        m_app->set_text_input(wants_text ? std::optional(platform::TextInput{}) : std::nullopt);
    }
}

bool DebugOverlay::wants_pointer() const {
    return m_visible && m_backend != nullptr && m_backend->wants_pointer();
}

bool DebugOverlay::wants_keyboard() const {
    return m_visible && m_backend != nullptr && m_backend->wants_keyboard();
}

// --- MenuSteps ----------------------------------------------------------------------------------

std::span<const ui::Navigation> MenuSteps::update(const InputActions& input, float delta_seconds) {
    using ui::Navigation;
    constexpr std::array<std::pair<std::string_view, Navigation>, 4> k_directions{{
        {"ui_up", Navigation::Up},
        {"ui_down", Navigation::Down},
        {"ui_left", Navigation::Left},
        {"ui_right", Navigation::Right},
    }};
    m_steps.clear();
    // Actions come with the configuration, which an App reads as it starts running.
    if (!input.has("ui_up")) {
        return m_steps;
    }

    // A direction pressed this frame steps at once, and is the one held from now on.
    bool pressed = false;
    for (std::size_t index = 0; index < k_directions.size(); ++index) {
        if (input.was_pressed(k_directions[index].first)) {
            m_held = static_cast<std::int8_t>(index);
            m_until_repeat = k_repeat_delay;
            m_steps.push_back(k_directions[index].second);
            pressed = true;
            break;
        }
    }
    if (!pressed && m_held >= 0) {
        const auto& [action, step] = k_directions[static_cast<std::size_t>(m_held)];
        if (!input.is_down(action)) {
            m_held = -1;
        } else if (m_until_repeat -= delta_seconds; m_until_repeat <= 0.0f) {
            m_steps.push_back(step);
            // A long frame steps once, not once for each interval it held.
            m_until_repeat = std::max(m_until_repeat + k_repeat_interval, 0.0f);
        }
    }
    if (input.has("ui_accept") && input.was_pressed("ui_accept")) {
        m_steps.push_back(Navigation::Accept);
    }
    return m_steps;
}

// --- The aiming cursor's reticle ---------------------------------------------------------------

namespace {

constexpr int k_reticle_segments = 32;

// A ring from `inner` to `outer` pixels around `centre`, or a disc for an `inner` of 0.
void append_ring(ui::DrawList& list, core::Vec2 centre, float inner, float outer,
                 std::uint32_t color) {
    const auto first = static_cast<std::uint32_t>(list.vertices.size());
    constexpr float k_turn = 6.28318530718f;
    for (int segment = 0; segment < k_reticle_segments; ++segment) {
        const float angle = k_turn * static_cast<float>(segment) / k_reticle_segments;
        const core::Vec2 direction{std::cos(angle), std::sin(angle)};
        list.vertices.push_back(ui::Vertex{.position = centre + direction * inner, .color = color});
        list.vertices.push_back(ui::Vertex{.position = centre + direction * outer, .color = color});
    }
    for (std::uint32_t segment = 0; segment < k_reticle_segments; ++segment) {
        const std::uint32_t next = (segment + 1) % k_reticle_segments;
        const std::uint32_t in = first + 2 * segment;
        const std::uint32_t out = in + 1;
        const std::uint32_t next_in = first + 2 * next;
        const std::uint32_t next_out = next_in + 1;
        list.indices.insert(list.indices.end(), {in, out, next_out, in, next_out, next_in});
    }
}

} // namespace

void append_reticle(ui::DrawList& list, core::Vec2 centre, float scale) {
    const auto first_index = static_cast<std::uint32_t>(list.indices.size());
    // Colors are RGBA with red in the lowest byte.
    constexpr std::uint32_t k_edge = 0xa0000000;
    constexpr std::uint32_t k_light = 0xffffffff;
    append_ring(list, centre, 10.0f * scale, 16.0f * scale, k_edge);
    append_ring(list, centre, 11.5f * scale, 14.5f * scale, k_light);
    append_ring(list, centre, 0.0f, 3.5f * scale, k_edge);
    append_ring(list, centre, 0.0f, 2.0f * scale, k_light);
    list.commands.push_back(ui::DrawCommand{
        .first_index = first_index,
        .index_count = static_cast<std::uint32_t>(list.indices.size()) - first_index,
    });
}

// --- UserInterface ------------------------------------------------------------------------------

UserInterface::~UserInterface() {
    m_language_changed.reset();
    m_subscriptions.clear();
    if (m_renderer != nullptr) {
        m_renderer->clear_ui_layer(UiLayer::Game);
        m_renderer->clear_ui_layer(UiLayer::Cursor);
    }
}

core::Result<void> UserInterface::initialize(App& app, Renderer& renderer) {
    core::Result<std::unique_ptr<ui::GameUi>> backend = app.create_module<ui::GameUi>();
    if (!backend.has_value()) {
        return backend.error();
    }
    return initialize(app, renderer, std::move(backend).value());
}

core::Result<void> UserInterface::initialize(App& app, Renderer& renderer,
                                             std::unique_ptr<ui::GameUi> backend) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "UserInterface needs a backend"};
    }
    if (core::Result<void> ready = backend->initialize(renderer.ui_host()); !ready.has_value()) {
        return ready;
    }
    m_backend = std::move(backend);
    m_backend->set_text_scale(m_text_scale);
    m_engine_fonts = false;
    m_renderer = &renderer;
    if (const auto use = app.config().get_string("on_screen_keyboard.use")) {
        const std::optional<OnScreenKeyboardUse> parsed = parse_on_screen_keyboard_use(*use);
        if (!parsed.has_value()) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                "on_screen_keyboard.use must be \"auto\", \"always\" or \"never\""};
        }
        m_keyboard_use = *parsed;
    }
    m_subscriptions =
        subscribe_input(app.events(), &m_origin,
                        [this, &app](const platform::Event& event) { forward(app, event); });
    m_subscriptions.push_back(app.events().subscribe<platform::TextInputClosed>(
        [this](const platform::TextInputClosed&) {
            // The platform turned typing off by itself.
            m_text_input.reset();
            finish_typing();
        }));
    return {};
}

core::Result<void> UserInterface::use_localization(App& app, const Localization& text) {
    if (m_backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "UserInterface must be initialized before it translates"};
    }
    // Without languages, as without a localization module, documents keep their own text rather
    // than show their keys.
    if (text.languages().empty()) {
        return {};
    }
    m_text = &text;
    m_backend->set_translator([&text](std::string_view key) { return text.text(key); });
    const auto follow = [this]() -> core::Result<void> {
        // The language's font first, so the translated text has its characters.
        if (const std::optional<std::string> font = m_text->font();
            font.has_value() && std::ranges::find(m_fonts, *font) == m_fonts.end()) {
            if (core::Result<void> loaded = m_backend->load_fallback_font(*font);
                !loaded.has_value()) {
                return loaded;
            }
            m_fonts.push_back(*font);
        }
        m_backend->set_right_to_left(m_text->is_right_to_left());
        m_backend->translate_documents();
        return {};
    };
    m_language_changed = app.events().subscribe<LanguageChanged>([follow](const LanguageChanged&) {
        if (const core::Result<void> followed = follow(); !followed.has_value()) {
            DREAM_LOG_WARNING("The interface's text can't follow the language: {}",
                              followed.error().message);
        }
    });
    return follow();
}

void UserInterface::forward(App& app, const platform::Event& event) {
    // Pausing and resuming still reach it, which aren't the player's input.
    if (!m_input_enabled && !std::holds_alternative<platform::AppPaused>(event) &&
        !std::holds_alternative<platform::AppResumed>(event)) {
        return;
    }
    // Phones hide their keyboard while the player is in another app, and not all bring it back.
    if (std::holds_alternative<platform::AppPaused>(event) && m_text_input.has_value() &&
        app.has_screen_keyboard()) {
        m_text_input.reset();
        app.set_text_input(std::nullopt);
        finish_typing();
    }
    const auto* const key = std::get_if<platform::KeyChanged>(&event);
    const bool leaves = key != nullptr && (key->key == platform::Key::Escape ||
                                           key->key == platform::Key::Back);
    // A real keyboard still types while the engine's is open, though its keys have the focus.
    if (m_keyboard.is_open()) {
        if (const auto* const typed = std::get_if<platform::TextEntered>(&event)) {
            m_keyboard.type(typed->text);
            return;
        }
        if (leaves) {
            if (key->pressed) {
                close_keyboard();
            }
            return;
        }
        if (key != nullptr && key->key == platform::Key::Backspace) {
            if (key->pressed) {
                m_keyboard.press(key->key);
            }
            return;
        }
    }
    const bool typing = key != nullptr && key->pressed && m_text_input.has_value();
    m_backend->handle_event(event);
    // A phone's keyboard covers the screen, so it goes once its Enter finished the field.
    if (typing && (leaves ||
                   (key->key == platform::Key::Enter && !m_text_input->multiline &&
                    app.has_screen_keyboard()))) {
        finish_typing();
    }
}

void UserInterface::finish_typing() {
    m_typing_ended = true;
    // A gamepad's focus stays on the field, to step on from.
    if (std::exchange(m_accepted_field, 0) == 0) {
        m_backend->clear_focus();
    }
}

void UserInterface::close_keyboard() {
    // The field isn't newly focused as it gets the focus back.
    m_focused_field = m_keyboard.field().has_value() ? m_keyboard.field()->input.field : 0;
    m_keyboard.close();
    m_accepted_field = 0;
    m_typing_ended = true;
}

OnScreenKeyboard* UserInterface::load_keyboard(App& app) {
    if (!m_keyboard_loaded && !m_keyboard_failed) {
        const std::string document(app.config()
                                       .get_string("on_screen_keyboard.document")
                                       .value_or(OnScreenKeyboard::k_document));
        const core::Result<void> ready = m_keyboard.initialize(*this, document);
        m_keyboard_loaded = ready.has_value();
        m_keyboard_failed = !ready.has_value();
        if (m_keyboard_failed) {
            DREAM_LOG_WARNING("The engine's on-screen keyboard can't be shown: {}",
                              ready.error().message);
        }
    }
    return m_keyboard_loaded ? &m_keyboard : nullptr;
}

bool UserInterface::accept_field(App& app) {
    const std::optional<ui::TextField> field = m_backend->text_field();
    if (!field.has_value()) {
        return false;
    }
    if (!app.has_screen_keyboard() || m_keyboard_use == OnScreenKeyboardUse::Always) {
        if (m_keyboard_use == OnScreenKeyboardUse::Never || field->element_id.empty()) {
            return false;
        }
        OnScreenKeyboard* const keyboard = load_keyboard(app);
        if (keyboard == nullptr) {
            return false;
        }
        keyboard->open(*field, true, m_height);
    }
    m_accepted_field = field->input.field;
    return true;
}

void UserInterface::update_text_input(App& app, bool gamepad) {
    const std::optional<ui::TextField> field = m_backend->text_field();
    const std::uint64_t focused = field.has_value() ? field->input.field : 0;
    const bool newly_focused = focused != 0 && focused != m_focused_field;
    m_focused_field = focused;

    // A field a pointer focused, while the engine's keyboard serves them all.
    if (newly_focused && !gamepad && m_keyboard_use == OnScreenKeyboardUse::Always &&
        !field->element_id.empty() &&
        (!m_keyboard.is_open() || m_keyboard.field()->input.field != focused)) {
        if (OnScreenKeyboard* const keyboard = load_keyboard(app)) {
            keyboard->open(*field, false, m_height);
        }
    }
    if (m_keyboard.is_open() && !m_backend->is_visible(m_keyboard.field()->document)) {
        close_keyboard();
    }
    if (!m_keyboard.is_open() && m_accepted_field != focused) {
        m_accepted_field = 0;
    }

    std::optional<platform::TextInput> wanted;
    const bool accepted = !gamepad || m_accepted_field != 0;
    if (m_keyboard.is_open()) {
        // For a real keyboard beside it. A phone's own would cover it.
        if (!app.has_screen_keyboard()) {
            wanted = m_keyboard.field()->input;
        }
    } else if (field.has_value()) {
        // Where a keyboard would cover the screen, a gamepad only steps over fields until it
        // accepts one.
        const bool engine = m_keyboard_use == OnScreenKeyboardUse::Always && m_keyboard_loaded;
        if (!app.has_screen_keyboard() || (accepted && !engine)) {
            wanted = field->input;
        }
    } else if (m_backend->wants_text()) {
        // A backend that doesn't say which field.
        wanted = platform::TextInput{};
    }
    if (wanted.has_value()) {
        wanted->area.x += static_cast<std::int32_t>(m_origin.x);
        wanted->area.y += static_cast<std::int32_t>(m_origin.y);
    }
    if (wanted != m_text_input) {
        m_text_input = wanted;
        app.set_text_input(wanted);
    }
    m_typing = m_keyboard.is_open() || (wanted.has_value() && accepted) ||
               std::exchange(m_typing_ended, false);
}

void UserInterface::set_text_scale(float scale) {
    m_text_scale = std::clamp(scale, 0.5f, 3.0f);
    if (m_backend != nullptr) {
        m_backend->set_text_scale(m_text_scale);
    }
}

core::Result<void> UserInterface::load_engine_fonts() {
    if (m_engine_fonts) {
        return {};
    }
    for (const std::string_view font :
         {"assets:/dream/fonts/LatoLatin-Regular.ttf", "assets:/dream/fonts/LatoLatin-Bold.ttf"}) {
        if (const core::Result<void> loaded = m_backend->load_font(font); !loaded.has_value()) {
            return loaded;
        }
    }
    m_engine_fonts = true;
    return {};
}

void UserInterface::update(App& app, float delta_seconds) {
    DREAM_PROFILE_ZONE("Interface update");
    m_renderer->release_ui_textures();
    // First, as the cursor's position is given relative to the safe area.
    const ui::FrameInfo frame = frame_info(app, delta_seconds, m_origin);
    const InputActions& input = app.input();
    // While the cursor is on, the sticks aim rather than step through menus.
    const bool stepping = m_input_enabled && !input.cursor_enabled();
    const bool gamepad = input.last_source() == InputActions::Source::Gamepad;
    m_height = frame.size.height;
    // Before the backend's update, which makes what the steps did this frame's events.
    if (stepping && gamepad) {
        m_backend->focus_first();
    }
    if (stepping) {
        if (m_keyboard.is_open() && input.has("ui_back") && input.was_pressed("ui_back")) {
            close_keyboard();
        }
        for (const ui::Navigation step : m_steps.update(input, delta_seconds)) {
            if (step != ui::Navigation::Accept || m_keyboard.is_open() || !accept_field(app)) {
                m_backend->navigate(step);
            }
        }
    } else {
        // A direction held as input comes back steps only once pressed again.
        m_steps.release();
    }
    const bool cursor_shown = input.cursor_visible();
    if (cursor_shown && m_input_enabled) {
        const InputActions::PointerPosition pointer = input.pointer_position();
        const core::Vec2 cursor{pointer.x, pointer.y};
        if (!m_cursor_sent.has_value() || m_cursor_sent->x != cursor.x ||
            m_cursor_sent->y != cursor.y) {
            m_cursor_sent = cursor;
            m_backend->handle_event(platform::PointerMoved{cursor.x - m_origin.x,
                                                           cursor.y - m_origin.y});
        }
    } else {
        m_cursor_sent.reset();
    }
    m_backend->update(frame);
    // Copied first, because a listener may change the interface, into a list kept from frame to
    // frame.
    m_events.assign(m_backend->events().begin(), m_backend->events().end());
    for (const ui::UiEvent& event : m_events) {
        // The engine's keyboard is its own business: the game hears what it does to the field.
        const std::uint64_t typed_in =
            m_keyboard.is_open() ? m_keyboard.field()->input.field : 0;
        if (m_keyboard.handle(event)) {
            if (typed_in != 0 && !m_keyboard.is_open()) {
                m_focused_field = typed_in;
                m_accepted_field = 0;
                m_typing_ended = true;
            }
            continue;
        }
        app.events().publish(UiEventPublished{event});
    }
    m_renderer->set_ui_layer(UiLayer::Game, m_backend->render(), m_origin);
    if (cursor_shown) {
        const InputActions::PointerPosition pointer = input.pointer_position();
        m_reticle.clear();
        append_reticle(m_reticle, core::Vec2{pointer.x, pointer.y}, app.display_scale());
        m_renderer->set_ui_layer(UiLayer::Cursor, m_reticle);
        m_reticle_drawn = true;
    } else if (m_reticle_drawn) {
        m_renderer->clear_ui_layer(UiLayer::Cursor);
        m_reticle_drawn = false;
    }

    update_text_input(app, gamepad);
}

bool UserInterface::wants_pointer() const {
    return m_backend != nullptr && m_backend->wants_pointer();
}

} // namespace dream::runtime
