#include "dream/runtime/conversation.h"

#include "dream/core/log.h"
#include "dream/runtime/app.h"
#include "dream/runtime/localization.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <format>
#include <utility>
#include <variant>

namespace dream::runtime {
namespace {

using dialogue::Value;

// Longer than this, or with a sentence's marks in it, what comes before ": " isn't a name.
constexpr std::size_t k_longest_name = 40;
constexpr std::string_view k_not_in_names = ".,;!?\"\n";

std::string_view trimmed(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// The speaker that "Guard: Who are you?" begins with, and what is said.
std::pair<std::string_view, std::string_view> split_speaker(std::string_view text) {
    const std::size_t colon = text.find(": ");
    if (colon == std::string_view::npos || colon == 0 || colon > k_longest_name ||
        text.substr(0, colon).find_first_of(k_not_in_names) != std::string_view::npos) {
        return {{}, text};
    }
    return {trimmed(text.substr(0, colon)), trimmed(text.substr(colon + 2))};
}

std::string written(const Value& value) {
    if (const auto* flag = std::get_if<bool>(&value)) {
        return *flag ? "true" : "false";
    }
    if (const auto* whole = std::get_if<std::int64_t>(&value)) {
        return std::to_string(*whole);
    }
    if (const auto* real = std::get_if<double>(&value)) {
        return std::format("{}", static_cast<float>(*real));
    }
    return std::get<std::string>(value);
}

// Past the letter at `at`, which may be several bytes.
std::size_t after_letter(std::string_view text, std::size_t at) {
    ++at;
    while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0u) == 0x80u) {
        ++at;
    }
    return std::min(at, text.size());
}

} // namespace

std::optional<std::string_view> Said::tag(std::string_view name) const {
    for (const std::string& one : tags) {
        const std::string_view whole = one;
        const std::size_t colon = whole.find(':');
        if (trimmed(whole.substr(0, colon)) == name) {
            return colon == std::string_view::npos ? std::string_view()
                                                   : trimmed(whole.substr(colon + 1));
        }
    }
    return std::nullopt;
}

Conversation::~Conversation() {
    close();
}

core::Result<void> Conversation::initialize(App& app, const Localization* text) {
    auto module = app.create_module<dialogue::Dialogue>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, text, std::move(module).value());
}

core::Result<void> Conversation::initialize(App& app, const Localization* text,
                                            std::unique_ptr<dialogue::Dialogue> module) {
    close();
    m_module = std::move(module);
    m_files = &app.files();
    m_text = text;
    return {};
}

core::Result<void> Conversation::open(std::string_view path) {
    if (m_module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "initialize the conversation first"};
    }
    std::vector<std::byte> file;
    if (const std::string_view ending = m_module->file_extension(); !ending.empty()) {
        const std::size_t name = path.find_last_of('/') + 1;
        const std::size_t dot = path.find_last_of('.');
        const bool has_ending = dot != std::string_view::npos && dot > name;
        const std::string made =
            std::format("{}.{}", has_ending ? path.substr(0, dot) : path, ending);
        auto read = m_files->read(made);
        if (!read.has_value()) {
            return read.error();
        }
        file = std::move(read).value();
    }
    const auto story = m_module->create_story(file);
    if (!story.has_value()) {
        return core::Error{story.error().code, std::format("{}: {}", path, story.error().message)};
    }
    close();
    m_story = story.value();
    m_open = true;
    m_path = path;
    for (const Named& one : m_functions) {
        m_module->set_function(m_story, one.name, one.function);
    }
    return {};
}

void Conversation::close() {
    stop();
    if (std::exchange(m_open, false)) {
        m_module->destroy_story(m_story);
    }
}

void Conversation::set_function(std::string_view name, dialogue::Function function) {
    if (m_open) {
        m_module->set_function(m_story, name, function);
    }
    const auto found = std::ranges::find(m_functions, name, &Named::name);
    if (found != m_functions.end()) {
        found->function = std::move(function);
    } else {
        m_functions.push_back({.name = std::string(name), .function = std::move(function)});
    }
}

core::Result<void> Conversation::start(std::string_view place) {
    stop();
    if (!m_open) {
        return core::Error{core::ErrorCode::InvalidArgument, "no story is open"};
    }
    if (auto started = m_module->start(m_story, place); !started.has_value()) {
        return started;
    }
    m_talking = true;
    go_on();
    return {};
}

void Conversation::stop() {
    m_turn += m_talking ? 1 : 0;
    m_talking = false;
    m_line = {};
    m_choices.clear();
    m_shown = 0;
    m_owed = 0.0f;
}

void Conversation::go_on() {
    ++m_turn;
    m_choices.clear();
    // Nothing may be left to say after a choice, so what was said stays beside the next choices.
    auto next = m_module->next(m_story);
    if (!next.has_value()) {
        DREAM_LOG_ERROR("{}: {}", m_path, next.error().message);
        stop();
        return;
    }
    if (next.value().has_value()) {
        m_line = read(*next.value());
        m_shown = 0;
        m_owed = 0.0f;
        if (m_options.letters_per_second <= 0.0f) {
            m_shown = m_line.text.size();
        }
    }
    if (m_module->goes_on(m_story)) {
        return;
    }
    for (const dialogue::Line& choice : m_module->choices(m_story)) {
        m_choices.push_back(read(choice));
    }
    if (!next.value().has_value() && m_choices.empty()) {
        stop();
    }
}

Said Conversation::read(const dialogue::Line& line) const {
    Said said{.tags = line.tags};
    std::string_view text = trimmed(line.text);
    const auto [id, words] = split_speaker(text);
    said.speaker_id = said.tag("speaker").value_or(id);
    said.speaker = said.speaker_id;
    // A tag names the speaker in place of the text, which may then hold a ": " of its own.
    said.text = said.tag("speaker").has_value() ? text : words;
    if (m_text == nullptr) {
        return said;
    }
    if (!said.speaker_id.empty() && m_text->has(said.speaker_id)) {
        said.speaker = m_text->text(said.speaker_id);
    }
    if (const auto key = said.tag("id"); key.has_value() && m_text->has(*key)) {
        said.text = fill(m_text->message(*key));
    }
    return said;
}

std::string Conversation::fill(std::string_view message) const {
    return Localization::fill(message, [this](std::string_view name) -> std::optional<std::string> {
        const auto value = m_module->variable(m_story, name);
        return value.has_value() ? std::optional(written(*value)) : std::nullopt;
    });
}

std::string_view Conversation::shown() const noexcept {
    return std::string_view(m_line.text).substr(0, m_shown);
}

bool Conversation::is_all_shown() const noexcept {
    return m_shown >= m_line.text.size();
}

std::span<const Said> Conversation::choices() const noexcept {
    return is_all_shown() ? std::span<const Said>(m_choices) : std::span<const Said>();
}

void Conversation::advance() {
    if (!m_talking) {
        return;
    }
    if (!is_all_shown()) {
        m_shown = m_line.text.size();
    } else if (m_choices.empty()) {
        go_on();
    }
}

bool Conversation::choose(std::size_t index) {
    if (index >= choices().size()) {
        return false;
    }
    if (auto chosen = m_module->choose(m_story, index); !chosen.has_value()) {
        DREAM_LOG_ERROR("{}: {}", m_path, chosen.error().message);
        stop();
        return true;
    }
    go_on();
    return true;
}

void Conversation::update(float seconds) {
    if (!m_talking || is_all_shown()) {
        return;
    }
    if (m_options.letters_per_second <= 0.0f) {
        m_shown = m_line.text.size();
        return;
    }
    m_owed += seconds * m_options.letters_per_second;
    while (m_owed >= 1.0f && !is_all_shown()) {
        m_shown = after_letter(m_line.text, m_shown);
        m_owed -= 1.0f;
    }
}

bool Conversation::set(std::string_view name, const Value& value) {
    if (!m_open) {
        return false;
    }
    if (const auto done = m_module->set_variable(m_story, name, value); !done.has_value()) {
        DREAM_LOG_WARNING("{}: can't set '{}': {}", m_path, name, done.error().message);
        return false;
    }
    return true;
}

std::optional<Value> Conversation::get(std::string_view name) const {
    return m_open ? m_module->variable(m_story, name) : std::nullopt;
}

bool Conversation::is_set(std::string_view name) const {
    const std::optional<Value> value = get(name);
    const bool* const flag = value.has_value() ? std::get_if<bool>(&*value) : nullptr;
    return flag != nullptr && *flag;
}

core::Result<std::vector<std::byte>> Conversation::save() const {
    if (!m_open) {
        return core::Error{core::ErrorCode::InvalidArgument, "no story is open"};
    }
    if (m_talking) {
        return core::Error{core::ErrorCode::InvalidArgument, "save once the conversation is over"};
    }
    return m_module->save(m_story);
}

core::Result<void> Conversation::load(std::span<const std::byte> saved) {
    if (!m_open) {
        return core::Error{core::ErrorCode::InvalidArgument, "no story is open"};
    }
    auto loaded = m_module->load(m_story, saved);
    if (loaded.has_value()) {
        stop();
    }
    return loaded;
}

} // namespace dream::runtime
