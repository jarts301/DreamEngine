// Keeps values in memory, and writes them as lines of text for the game's saves:
//
//     world_state 1
//     house/hall/chest/open<tab>b<tab>1
//
// Numbers with a fraction are written as their bits, so they come back exactly as they were
// whatever the player's language.

#include "dream/core/module_registry.h"
#include "dream/world_state/world_state.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstddef>
#include <format>
#include <map>
#include <memory>
#include <utility>

namespace dream::modules {
namespace {

using namespace world_state;

constexpr std::string_view k_header = "world_state 1\n";

void write_text(std::string& to, std::string_view text) {
    for (const char letter : text) {
        switch (letter) {
        case '\\':
            to += "\\\\";
            break;
        case '\t':
            to += "\\t";
            break;
        case '\n':
            to += "\\n";
            break;
        case '\r':
            to += "\\r";
            break;
        default:
            to += letter;
        }
    }
}

std::optional<std::string> read_text(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] != '\\') {
            result += text[index];
            continue;
        }
        if (++index == text.size()) {
            return std::nullopt;
        }
        switch (text[index]) {
        case '\\':
            result += '\\';
            break;
        case 't':
            result += '\t';
            break;
        case 'n':
            result += '\n';
            break;
        case 'r':
            result += '\r';
            break;
        default:
            return std::nullopt;
        }
    }
    return result;
}

template <typename Number> std::optional<Number> read_whole(std::string_view text, int base) {
    Number number{};
    const char* const end = text.data() + text.size();
    const auto [stopped, error] = std::from_chars(text.data(), end, number, base);
    if (text.empty() || error != std::errc{} || stopped != end) {
        return std::nullopt;
    }
    return number;
}

std::optional<double> read_bits(std::string_view text) {
    const auto bits = read_whole<std::uint64_t>(text, 16);
    return bits.has_value() ? std::optional(std::bit_cast<double>(*bits)) : std::nullopt;
}

void write_value(std::string& to, const Value& value) {
    const auto bits = [](double number) {
        return std::format("{:x}", std::bit_cast<std::uint64_t>(number));
    };
    if (const bool* const flag = std::get_if<bool>(&value)) {
        to += *flag ? "b\t1" : "b\t0";
    } else if (const std::int64_t* const whole = std::get_if<std::int64_t>(&value)) {
        to += std::format("i\t{}", *whole);
    } else if (const double* const number = std::get_if<double>(&value)) {
        to += "d\t" + bits(*number);
    } else if (const std::string* const text = std::get_if<std::string>(&value)) {
        to += "s\t";
        write_text(to, *text);
    } else if (const auto* const list = std::get_if<std::vector<double>>(&value)) {
        to += "l\t";
        for (std::size_t index = 0; index < list->size(); ++index) {
            to += (index == 0 ? "" : " ") + bits((*list)[index]);
        }
    }
}

std::optional<Value> read_value(std::string_view kind, std::string_view text) {
    if (kind == "b" && (text == "0" || text == "1")) {
        return Value{text == "1"};
    }
    if (kind == "i") {
        const auto whole = read_whole<std::int64_t>(text, 10);
        return whole.has_value() ? std::optional(Value{*whole}) : std::nullopt;
    }
    if (kind == "d") {
        const auto number = read_bits(text);
        return number.has_value() ? std::optional(Value{*number}) : std::nullopt;
    }
    if (kind == "s") {
        auto string = read_text(text);
        return string.has_value() ? std::optional(Value{*std::move(string)}) : std::nullopt;
    }
    if (kind == "l") {
        std::vector<double> list;
        while (!text.empty()) {
            const std::size_t space = std::min(text.find(' '), text.size());
            const auto number = read_bits(text.substr(0, space));
            if (!number.has_value()) {
                return std::nullopt;
            }
            list.push_back(*number);
            text.remove_prefix(std::min(space + 1, text.size()));
        }
        return Value{std::move(list)};
    }
    return std::nullopt;
}

class SavedWorldState final : public WorldState {
public:
    void set(std::string_view key, Value value) override {
        m_values.insert_or_assign(std::string(key), std::move(value));
    }

    [[nodiscard]] std::optional<Value> get(std::string_view key) const override {
        const auto found = m_values.find(key);
        return found == m_values.end() ? std::nullopt : std::optional(found->second);
    }

    void erase(std::string_view key) override {
        if (const auto found = m_values.find(key); found != m_values.end()) {
            m_values.erase(found);
        }
    }

    void clear() override {
        m_values.clear();
    }

    [[nodiscard]] std::string write() const override {
        std::string text(k_header);
        for (const auto& [key, value] : m_values) {
            write_text(text, key);
            text += '\t';
            write_value(text, value);
            text += '\n';
        }
        return text;
    }

    [[nodiscard]] core::Result<void> read(std::string_view text) override {
        const auto damaged = [](std::size_t line) {
            return core::Error{core::ErrorCode::ParseError,
                               std::format("The world's state is damaged in line {}", line)};
        };
        if (!text.starts_with(k_header)) {
            return damaged(1);
        }
        text.remove_prefix(k_header.size());
        Values values;
        for (std::size_t line = 2; !text.empty(); ++line) {
            const std::size_t end = text.find('\n');
            // A last line without its end was cut short.
            if (end == std::string_view::npos) {
                return damaged(line);
            }
            const std::string_view whole = text.substr(0, end);
            text.remove_prefix(end + 1);
            const std::size_t first = whole.find('\t');
            const std::size_t second =
                first == std::string_view::npos ? first : whole.find('\t', first + 1);
            if (second == std::string_view::npos) {
                return damaged(line);
            }
            auto key = read_text(whole.substr(0, first));
            auto value =
                read_value(whole.substr(first + 1, second - first - 1), whole.substr(second + 1));
            if (!key.has_value() || !value.has_value()) {
                return damaged(line);
            }
            values.insert_or_assign(*std::move(key), *std::move(value));
        }
        m_values = std::move(values);
        return {};
    }

private:
    // In order, so the same values are always the same text.
    using Values = std::map<std::string, Value, std::less<>>;
    Values m_values;
};

core::Result<std::unique_ptr<WorldState>> create(const core::Config& /*config*/) {
    return std::unique_ptr<WorldState>{std::make_unique<SavedWorldState>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_world_state_saved(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<WorldState>{.name = "saved", .create = &create});
}

} // namespace dream::modules
