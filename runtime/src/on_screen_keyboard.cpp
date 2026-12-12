#include "dream/runtime/on_screen_keyboard.h"

#include "dream/runtime/ui.h"

#include <array>
#include <charconv>
#include <cstddef>
#include <string>
#include <utility>

namespace dream::runtime {
namespace {

constexpr std::array<std::pair<std::string_view, OnScreenKeyboardUse>, 3> k_uses{{
    {"auto", OnScreenKeyboardUse::Auto},
    {"always", OnScreenKeyboardUse::Always},
    {"never", OnScreenKeyboardUse::Never},
}};

constexpr std::string_view k_key = "dream_key_";

std::string key_id(std::size_t index) {
    return std::string(k_key) + std::to_string(index + 1);
}

} // namespace

std::string_view to_string(OnScreenKeyboardUse use) noexcept {
    for (const auto& [name, value] : k_uses) {
        if (value == use) {
            return name;
        }
    }
    return "auto";
}

std::optional<OnScreenKeyboardUse> parse_on_screen_keyboard_use(std::string_view name) noexcept {
    for (const auto& [known, value] : k_uses) {
        if (known == name) {
            return value;
        }
    }
    return std::nullopt;
}

core::Result<void> OnScreenKeyboard::initialize(UserInterface& interface,
                                                std::string_view document) {
    if (const core::Result<void> fonts = interface.load_engine_fonts(); !fonts.has_value()) {
        return fonts;
    }
    ui::GameUi& ui = interface.ui();
    const core::Result<ui::DocumentHandle> loaded = ui.load_document(document);
    if (!loaded.has_value()) {
        return loaded.error();
    }
    std::vector<Key> keys;
    while (const std::optional<std::string> value = ui.value(loaded.value(), key_id(keys.size()))) {
        const std::size_t space = value->find(' ');
        Key key{.plain = value->substr(0, space), .shifted = {}};
        key.shifted = space == std::string::npos ? key.plain : value->substr(space + 1);
        keys.push_back(std::move(key));
    }
    if (keys.empty()) {
        ui.close(loaded.value());
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::string(document) + " has no dream_key_1"};
    }
    m_ui = &ui;
    m_document = loaded.value();
    m_keys = std::move(keys);
    set_shift(false);
    return {};
}

void OnScreenKeyboard::open(const ui::TextField& field, bool focus_keys, std::uint32_t height) {
    if (m_ui == nullptr) {
        return;
    }
    const bool was_open = is_open();
    m_field = field;
    m_focus_keys = focus_keys;
    const platform::SurfaceRect& area = field.input.area;
    const bool top = std::int64_t{area.y} + area.height / 2 > height / 2;
    (void)m_ui->set_class(m_document, "dream_keyboard", "dream_top", top);
    if (!was_open) {
        show_page(field.input.kind == platform::TextInput::Kind::Number ? Page::Symbols
                                                                        : Page::Letters);
        set_shift(false);
        m_ui->show(m_document);
    }
    if (focus_keys) {
        m_focused = m_page == Page::Letters ? key_id(0) : std::string("dream_shift");
        (void)m_ui->focus(m_document, m_focused);
    } else {
        (void)m_ui->focus(field.document, field.element_id);
    }
}

void OnScreenKeyboard::close() {
    if (!is_open()) {
        return;
    }
    const ui::TextField field = *std::exchange(m_field, std::nullopt);
    m_ui->hide(m_document);
    if (m_focus_keys) {
        (void)m_ui->focus(field.document, field.element_id);
    } else {
        m_ui->clear_focus();
    }
}

bool OnScreenKeyboard::handle(const ui::UiEvent& event) {
    if (m_ui == nullptr || event.document != m_document) {
        return false;
    }
    if (!is_open() || event.kind != ui::UiEvent::Kind::Click) {
        return true;
    }
    const std::string_view id = event.element_id;
    m_focused = event.element_id;
    if (id.starts_with(k_key)) {
        std::size_t number = 0;
        const std::string_view digits = id.substr(k_key.size());
        (void)std::from_chars(digits.data(), digits.data() + digits.size(), number);
        if (number >= 1 && number <= m_keys.size()) {
            const Key& key = m_keys[number - 1];
            type(m_shift ? key.shifted : key.plain);
            // Shift is for one character, as on a phone.
            if (m_shift) {
                set_shift(false);
            }
        }
    } else if (id == "dream_space") {
        type(" ");
    } else if (id == "dream_backspace") {
        press(platform::Key::Backspace);
    } else if (id == "dream_shift") {
        set_shift(!m_shift);
    } else if (id == "dream_page_symbols") {
        show_page(m_page == Page::Symbols ? Page::Letters : Page::Symbols);
    } else if (id == "dream_page_accents") {
        show_page(m_page == Page::Accents ? Page::Letters : Page::Accents);
    } else if (id == "dream_done") {
        press(platform::Key::Enter);
        close();
    } else if (id == "dream_close") {
        close();
    }
    // Pressing a key with a pointer took the focus from the field.
    if (is_open() && !m_focus_keys) {
        (void)m_ui->focus(m_field->document, m_field->element_id);
    }
    return true;
}

void OnScreenKeyboard::type(std::string_view text) {
    send(platform::TextEntered{std::string(text)});
}

void OnScreenKeyboard::press(platform::Key key) {
    send(platform::KeyChanged{key, true});
    send(platform::KeyChanged{key, false});
}

void OnScreenKeyboard::send(const platform::Event& event) {
    if (!is_open() || !m_ui->focus(m_field->document, m_field->element_id)) {
        return;
    }
    (void)m_ui->handle_event(event);
    if (m_focus_keys) {
        (void)m_ui->focus(m_document, m_focused);
    }
}

void OnScreenKeyboard::show_page(Page page) {
    m_page = page;
    (void)m_ui->set_class(m_document, "dream_letters", "dream_hidden", page != Page::Letters);
    (void)m_ui->set_class(m_document, "dream_symbols", "dream_hidden", page != Page::Symbols);
    (void)m_ui->set_class(m_document, "dream_accents", "dream_hidden", page != Page::Accents);
    (void)m_ui->set_class(m_document, "dream_page_symbols", "dream_on", page == Page::Symbols);
    (void)m_ui->set_class(m_document, "dream_page_accents", "dream_on", page == Page::Accents);
}

void OnScreenKeyboard::set_shift(bool shift) {
    m_shift = shift;
    for (std::size_t index = 0; index < m_keys.size(); ++index) {
        (void)m_ui->set_text(m_document, key_id(index),
                             shift ? m_keys[index].shifted : m_keys[index].plain);
    }
    (void)m_ui->set_class(m_document, "dream_shift", "dream_on", shift);
}

} // namespace dream::runtime
