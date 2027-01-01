#include "ink_story.h"

#include <choice.h>
#include <globals.h>
#include <runner.h>
#include <snapshot.h>
#include <story.h>

#include <array>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <utility>

namespace dream::modules::ink_dialogue {
namespace {

// A story file begins with "INKB" as a number, its versions, and where each of its 7 parts is.
constexpr std::uint32_t k_magic = 0x494E4B42u;
constexpr std::size_t k_parts_at = 8;
constexpr std::size_t k_parts = 7;

// Before what inkcpp saves, which it trusts to be whole: this, and a hash of it.
constexpr std::array<char, 8> k_save_mark{'D', 'R', 'M', 'T', 'A', 'L', 'K', '1'};
constexpr std::size_t k_save_header = k_save_mark.size() + sizeof(std::uint64_t);

std::uint32_t number_at(std::span<const std::byte> file, std::size_t at) {
    std::uint32_t number = 0;
    std::memcpy(&number, file.data() + at, sizeof(number));
    return number;
}

// inkcpp reads the parts without checking that the file has them.
bool is_story(std::span<const std::byte> file) {
    if (file.size() < k_parts_at + k_parts * 8 || number_at(file, 0) != k_magic) {
        return false;
    }
    for (std::size_t part = 0; part < k_parts; ++part) {
        const std::uint64_t begin = number_at(file, k_parts_at + part * 8);
        const std::uint64_t size = number_at(file, k_parts_at + part * 8 + 4);
        if (begin + size > file.size()) {
            return false;
        }
    }
    // The last is what the story does.
    return number_at(file, k_parts_at + (k_parts - 1) * 8 + 4) != 0;
}

// FNV-1a.
std::uint64_t hash_of(std::span<const std::byte> bytes) {
    std::uint64_t hash = 0xcbf29ce484222325u;
    for (const std::byte one : bytes) {
        hash = (hash ^ static_cast<std::uint64_t>(one)) * 0x100000001b3u;
    }
    return hash;
}

using InkValue = ink::runtime::value;

Value from_ink(const InkValue& value) {
    switch (value.type) {
    case InkValue::Type::Bool:
        return value.get<InkValue::Type::Bool>();
    case InkValue::Type::Uint32:
        return static_cast<std::int64_t>(value.get<InkValue::Type::Uint32>());
    case InkValue::Type::Int32:
        return static_cast<std::int64_t>(value.get<InkValue::Type::Int32>());
    case InkValue::Type::Float:
        return static_cast<double>(value.get<InkValue::Type::Float>());
    case InkValue::Type::String:
        return std::string(value.get<InkValue::Type::String>());
    case InkValue::Type::List:
        break;
    }
    // A list as Ink writes it, such as "key, lamp".
    std::string names;
    const ink::runtime::list_interface* const list = value.get<InkValue::Type::List>();
    for (auto flag = list->begin(); flag != list->end(); ++flag) {
        names += names.empty() ? "" : ", ";
        names += (*flag).flag_name;
    }
    return names;
}

// inkcpp's whole numbers have 32 bits.
std::int32_t narrowed(std::int64_t whole) {
    using Limits = std::numeric_limits<std::int32_t>;
    if (whole < Limits::min() || whole > Limits::max()) {
        throw ink::ink_exception("the number is too large for a story");
    }
    return static_cast<std::int32_t>(whole);
}

// Valid as long as `value`.
InkValue to_ink(const Value& value) {
    if (const auto* flag = std::get_if<bool>(&value)) {
        return InkValue(*flag);
    }
    if (const auto* whole = std::get_if<std::int64_t>(&value)) {
        return InkValue(narrowed(*whole));
    }
    if (const auto* real = std::get_if<double>(&value)) {
        return InkValue(static_cast<float>(*real));
    }
    return InkValue(std::get<std::string>(value).c_str());
}

template <typename Work> Problem trying(Work&& work) {
    try {
        work();
        return std::nullopt;
    } catch (const std::exception& problem) {
        return problem.what();
    } catch (...) {
        return "the story failed";
    }
}

template <typename Source> Line read_line(const char* text, const Source& source) {
    Line line{.text = text, .tags = {}};
    for (ink::size_t tag = 0; tag < source.num_tags(); ++tag) {
        line.tags.emplace_back(source.get_tag(tag));
    }
    return line;
}

} // namespace

struct InkStory::State {
    // inkcpp reads from it all along.
    std::vector<unsigned char> file;
    std::unique_ptr<ink::runtime::story> story;
    ink::runtime::globals globals;
    ink::runtime::runner runner;
    std::vector<Line> choices;
    // Whether a conversation was begun: a new runner would say what is at the top of the file.
    bool talking = false;
    // As it was when the conversation began. A mistake in the story leaves `globals` half changed,
    // and nothing could be said after it.
    std::unique_ptr<ink::runtime::snapshot> before;
    // Where each stays, since a runner keeps a pointer to what it calls.
    std::map<std::string, Function, std::less<>> functions;

    // Each conversation has a runner of its own, so nothing is left of the one before.
    void make_runner() {
        talking = false;
        choices.clear();
        runner = story->new_runner(globals);
        for (auto& [name, function] : functions) {
            const Function* const called = &function;
            runner->bind(name.c_str(), [called](ink::size_t count, const InkValue* values) {
                std::vector<Value> arguments;
                // inkcpp gives the last first.
                for (ink::size_t left = count; left > 0; --left) {
                    arguments.push_back(from_ink(values[left - 1]));
                }
                thread_local Value answer;
                answer = (*called)(arguments);
                return to_ink(answer);
            });
        }
    }

    // Runs a part of the story, and goes back to `before` if it fails.
    template <typename Work> Problem playing(Work&& work) {
        Problem problem = trying(work);
        if (problem.has_value()) {
            const Problem lost = trying([&] {
                globals = story->new_globals_from_snapshot(*before);
                make_runner();
            });
            if (lost.has_value()) {
                *problem += "; " + *lost;
            }
        }
        return problem;
    }

    void find_choices() {
        choices.clear();
        if (!runner->can_continue()) {
            for (const ink::runtime::choice& choice : *runner) {
                choices.push_back(read_line(choice.text(), choice));
            }
        }
    }
};

InkStory::InkStory() : m_state(std::make_unique<State>()) {}
InkStory::~InkStory() = default;

Problem InkStory::open(std::span<const std::byte> file) {
    if (!is_story(file)) {
        return "it isn't a story the build made";
    }
    return trying([&] {
        State& state = *m_state;
        const auto* const bytes = reinterpret_cast<const unsigned char*>(file.data());
        state.file.assign(bytes, bytes + file.size());
        state.story.reset(ink::runtime::story::from_binary(
            state.file.data(), static_cast<ink::size_t>(state.file.size()), false));
        state.globals = state.story->new_globals();
        // Gives the variables their first values.
        state.make_runner();
    });
}

void InkStory::set_function(std::string_view name, Function function) {
    m_state->functions.insert_or_assign(std::string(name), std::move(function));
}

Problem InkStory::start(const std::string& place, bool& found) {
    found = false;
    return trying([&] {
        m_state->make_runner();
        m_state->before.reset(m_state->globals->create_snapshot());
        found = m_state->runner->move_to(place.c_str());
        m_state->talking = found;
    });
}

Problem InkStory::next(std::optional<Line>& line) {
    line.reset();
    return m_state->playing([&] {
        if (!m_state->talking) {
            return;
        }
        ink::runtime::runner& runner = m_state->runner;
        while (runner->can_continue()) {
            Line read = read_line(runner->getline().c_str(), *runner.get());
            const bool blank = read.text.find_first_not_of(" \t\r\n") == std::string::npos;
            if (!blank || !read.tags.empty()) {
                line = std::move(read);
                break;
            }
        }
        m_state->find_choices();
    });
}

bool InkStory::goes_on() const {
    return m_state->talking && m_state->runner->can_continue();
}

const std::vector<Line>& InkStory::choices() const noexcept {
    return m_state->choices;
}

Problem InkStory::choose(std::size_t index) {
    return m_state->playing([&] {
        m_state->choices.clear();
        m_state->runner->choose(static_cast<ink::size_t>(index));
    });
}

std::optional<Value> InkStory::variable(const std::string& name) const {
    std::optional<Value> found;
    // A variable of a kind nobody else knows, such as a place in the story, is as good as none.
    (void)trying([&] {
        const auto value = m_state->globals->get<InkValue>(name.c_str());
        if (value.has_value()) {
            found = from_ink(value.value());
        }
    });
    return found;
}

Problem InkStory::set_variable(const std::string& name, const Value& value) {
    Problem wrong;
    const Problem failed = trying([&] {
        ink::runtime::globals& globals = m_state->globals;
        const auto before = globals->get<InkValue>(name.c_str());
        if (!before.has_value()) {
            wrong = "the story has no such variable";
            return;
        }
        InkValue set = to_ink(value);
        // Ink has one kind of number to whoever writes it: the variable's own is kept.
        if (before.value().type == InkValue::Type::Float && set.type == InkValue::Type::Int32) {
            set = InkValue(static_cast<float>(set.get<InkValue::Type::Int32>()));
        }
        if (before.value().type != set.type || !globals->set<InkValue>(name.c_str(), set)) {
            wrong = "the story's variable is of another kind";
        }
    });
    return failed.has_value() ? failed : wrong;
}

Problem InkStory::save(std::vector<std::byte>& saved) {
    return trying([&] {
        // A runner that says nothing yet, whose save still fits once the story has changed.
        m_state->make_runner();
        const std::unique_ptr<ink::runtime::snapshot> snapshot(
            m_state->globals->create_snapshot());
        const auto* const data = reinterpret_cast<const std::byte*>(snapshot->get_data());
        const std::span<const std::byte> all(data, snapshot->get_data_len());
        const std::uint64_t hash = hash_of(all);
        saved.resize(k_save_header);
        std::memcpy(saved.data(), k_save_mark.data(), k_save_mark.size());
        std::memcpy(saved.data() + k_save_mark.size(), &hash, sizeof(hash));
        saved.insert(saved.end(), all.begin(), all.end());
    });
}

Problem InkStory::load(std::span<const std::byte> saved) {
    std::uint64_t hash = 0;
    if (saved.size() > k_save_header) {
        std::memcpy(&hash, saved.data() + k_save_mark.size(), sizeof(hash));
    }
    if (saved.size() <= k_save_header ||
        std::memcmp(saved.data(), k_save_mark.data(), k_save_mark.size()) != 0 ||
        hash_of(saved.subspan(k_save_header)) != hash) {
        return "what was saved is damaged";
    }
    Problem wrong;
    const Problem failed = trying([&] {
        const auto* const data =
            reinterpret_cast<const unsigned char*>(saved.data()) + k_save_header;
        const std::unique_ptr<ink::runtime::snapshot> snapshot(
            ink::runtime::snapshot::from_binary(
                data, static_cast<ink::size_t>(saved.size() - k_save_header), false));
        ink::runtime::globals loaded = m_state->story->new_globals_from_snapshot(*snapshot);
        if (!loaded) {
            wrong = "the story has changed too much since it was saved";
            return;
        }
        m_state->globals = loaded;
        m_state->make_runner();
    });
    return failed.has_value() ? failed : wrong;
}

} // namespace dream::modules::ink_dialogue
