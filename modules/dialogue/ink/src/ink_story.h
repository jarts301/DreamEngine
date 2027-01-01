#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dream::modules::ink_dialogue {

// inkcpp reports a story's mistakes with exceptions, which the engine is built without. This is all
// of the module that touches it, in a library of its own built with them (see CMakeLists.txt), and
// none leaves it: what can fail returns what went wrong, or nothing when it worked.

using Value = std::variant<bool, std::int64_t, double, std::string>;
using Function = std::function<Value(std::span<const Value> arguments)>;
using Problem = std::optional<std::string>;

struct Line {
    std::string text;
    std::vector<std::string> tags;
};

class InkStory {
public:
    InkStory();
    ~InkStory();
    InkStory(const InkStory&) = delete;
    InkStory& operator=(const InkStory&) = delete;

    [[nodiscard]] Problem open(std::span<const std::byte> file);
    void set_function(std::string_view name, Function function);

    // `found` says whether the story has the place.
    [[nodiscard]] Problem start(const std::string& place, bool& found);
    [[nodiscard]] Problem next(std::optional<Line>& line);
    [[nodiscard]] bool goes_on() const;
    [[nodiscard]] const std::vector<Line>& choices() const noexcept;
    [[nodiscard]] Problem choose(std::size_t index);

    [[nodiscard]] std::optional<Value> variable(const std::string& name) const;
    [[nodiscard]] Problem set_variable(const std::string& name, const Value& value);

    [[nodiscard]] Problem save(std::vector<std::byte>& saved);
    [[nodiscard]] Problem load(std::span<const std::byte> saved);

private:
    struct State;
    std::unique_ptr<State> m_state;
};

} // namespace dream::modules::ink_dialogue
