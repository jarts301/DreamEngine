// gettext's .po files (ADR 0098), the format translators' tools such as Poedit, Weblate and
// Crowdin read and write. A game uses keys as message ids, and each language's file holds their
// translations:
//
//     msgid ""
//     msgstr ""
//     "Plural-Forms: nplurals=3; plural=(n==1 ? 0 : n%10>=2 && n%10<=4 && (n%100<10 || "
//     "n%100>=20) ? 1 : 2);\n"
//
//     msgid "menu.start"
//     msgstr "Zacznij"
//
//     msgid "coins"
//     msgid_plural "coins"
//     msgstr[0] "{n} moneta"
//     msgstr[1] "{n} monety"
//     msgstr[2] "{n} monet"
//
// Entries marked "#, fuzzy" and empty translations are left out, as gettext does, so the key falls
// back to the default language. Entries with a msgctxt are left out too: a game's keys are already
// unique. Without a Plural-Forms header, the rule is English's, n != 1.

#include "dream/core/module_registry.h"
#include "dream/localization/localization.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace localization;

// The plural expression: C's operators on unsigned numbers, with n the count.
class PluralRule {
public:
    static core::Result<PluralRule> parse(std::string_view text) {
        // The longest that gettext's languages need is about 100 characters. Reading goes one call
        // deeper for each bracket, so a damaged file could use up the stack.
        if (text.size() > k_most_characters) {
            return core::Error{
                core::ErrorCode::ParseError,
                std::format("The plural rule is longer than {} characters", k_most_characters)};
        }
        PluralRule rule;
        Parser parser{text, rule.m_nodes};
        const std::optional<std::size_t> root = parser.ternary();
        parser.skip_spaces();
        if (!root.has_value() || parser.position != text.size()) {
            return core::Error{core::ErrorCode::ParseError,
                               std::format("The plural rule '{}' doesn't read", text)};
        }
        rule.m_root = *root;
        return rule;
    }

    [[nodiscard]] std::uint64_t evaluate(std::uint64_t n) const {
        return evaluate(m_root, n);
    }

private:
    static constexpr std::size_t k_most_characters = 1000;

    enum class Op {
        Number,
        N,
        Not,
        Mul,
        Div,
        Mod,
        Add,
        Sub,
        Less,
        LessEq,
        Greater,
        GreaterEq,
        Equal,
        NotEqual,
        And,
        Or,
        Ternary
    };

    struct Node {
        Op op = Op::Number;
        std::uint64_t value = 0;
        std::size_t a = 0;
        std::size_t b = 0;
        std::size_t c = 0;
    };

    struct Parser {
        std::string_view text;
        std::vector<Node>& nodes;
        std::size_t position = 0;
        int depth = 0;

        void skip_spaces() {
            while (position < text.size() &&
                   (text[position] == ' ' || text[position] == '\t' || text[position] == '\n')) {
                ++position;
            }
        }

        bool take(std::string_view token) {
            skip_spaces();
            if (text.substr(position).starts_with(token)) {
                position += token.size();
                return true;
            }
            return false;
        }

        std::size_t add(Node node) {
            nodes.push_back(node);
            return nodes.size() - 1;
        }

        std::optional<std::size_t> ternary() {
            if (++depth > 64) {
                return std::nullopt;
            }
            const std::optional<std::size_t> condition = logical_or();
            if (condition.has_value() && take("?")) {
                const std::optional<std::size_t> yes = ternary();
                if (!yes.has_value() || !take(":")) {
                    return std::nullopt;
                }
                const std::optional<std::size_t> no = ternary();
                if (!no.has_value()) {
                    return std::nullopt;
                }
                --depth;
                return add(Node{.op = Op::Ternary, .a = *condition, .b = *yes, .c = *no});
            }
            --depth;
            return condition;
        }

        // A level of left-associative binary operators, tried in order, over `next`.
        template <typename Next> std::optional<std::size_t>
        binary(Next next, std::initializer_list<std::pair<std::string_view, Op>> operators) {
            std::optional<std::size_t> left = (this->*next)();
            while (left.has_value()) {
                bool matched = false;
                for (const auto& [token, op] : operators) {
                    // "<" must not take the start of "<=", nor "!" of "!=" and so on: longer
                    // tokens are listed first.
                    skip_spaces();
                    if (text.substr(position).starts_with(token)) {
                        position += token.size();
                        const std::optional<std::size_t> right = (this->*next)();
                        if (!right.has_value()) {
                            return std::nullopt;
                        }
                        left = add(Node{.op = op, .a = *left, .b = *right});
                        matched = true;
                        break;
                    }
                }
                if (!matched) {
                    break;
                }
            }
            return left;
        }

        std::optional<std::size_t> logical_or() {
            return binary(&Parser::logical_and, {{"||", Op::Or}});
        }
        std::optional<std::size_t> logical_and() {
            return binary(&Parser::equality, {{"&&", Op::And}});
        }
        std::optional<std::size_t> equality() {
            return binary(&Parser::relational, {{"==", Op::Equal}, {"!=", Op::NotEqual}});
        }
        std::optional<std::size_t> relational() {
            return binary(
                &Parser::additive,
                {{"<=", Op::LessEq}, {">=", Op::GreaterEq}, {"<", Op::Less}, {">", Op::Greater}});
        }
        std::optional<std::size_t> additive() {
            return binary(&Parser::multiplicative, {{"+", Op::Add}, {"-", Op::Sub}});
        }
        std::optional<std::size_t> multiplicative() {
            return binary(&Parser::unary, {{"*", Op::Mul}, {"/", Op::Div}, {"%", Op::Mod}});
        }

        std::optional<std::size_t> unary() {
            skip_spaces();
            if (text.substr(position).starts_with("!") &&
                !text.substr(position).starts_with("!=")) {
                ++position;
                const std::optional<std::size_t> operand = unary();
                if (!operand.has_value()) {
                    return std::nullopt;
                }
                return add(Node{.op = Op::Not, .a = *operand});
            }
            return primary();
        }

        std::optional<std::size_t> primary() {
            if (take("(")) {
                const std::optional<std::size_t> inner = ternary();
                if (!inner.has_value() || !take(")")) {
                    return std::nullopt;
                }
                return inner;
            }
            if (take("n")) {
                return add(Node{.op = Op::N});
            }
            skip_spaces();
            const std::size_t start = position;
            std::uint64_t value = 0;
            while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
                value = value * 10 + static_cast<std::uint64_t>(text[position] - '0');
                ++position;
            }
            if (position == start) {
                return std::nullopt;
            }
            return add(Node{.op = Op::Number, .value = value});
        }
    };

    [[nodiscard]] std::uint64_t evaluate(std::size_t index, std::uint64_t n) const {
        const Node& node = m_nodes[index];
        const auto a = [&] { return evaluate(node.a, n); };
        const auto b = [&] { return evaluate(node.b, n); };
        switch (node.op) {
        case Op::Number:
            return node.value;
        case Op::N:
            return n;
        case Op::Not:
            return a() == 0 ? 1 : 0;
        case Op::Mul:
            return a() * b();
        case Op::Div: {
            const std::uint64_t divisor = b();
            return divisor == 0 ? 0 : a() / divisor;
        }
        case Op::Mod: {
            const std::uint64_t divisor = b();
            return divisor == 0 ? 0 : a() % divisor;
        }
        case Op::Add:
            return a() + b();
        case Op::Sub:
            return a() - b();
        case Op::Less:
            return a() < b() ? 1 : 0;
        case Op::LessEq:
            return a() <= b() ? 1 : 0;
        case Op::Greater:
            return a() > b() ? 1 : 0;
        case Op::GreaterEq:
            return a() >= b() ? 1 : 0;
        case Op::Equal:
            return a() == b() ? 1 : 0;
        case Op::NotEqual:
            return a() != b() ? 1 : 0;
        case Op::And:
            return a() != 0 && b() != 0 ? 1 : 0;
        case Op::Or:
            return a() != 0 || b() != 0 ? 1 : 0;
        case Op::Ternary:
            return a() != 0 ? b() : evaluate(node.c, n);
        }
        return 0;
    }

    std::vector<Node> m_nodes;
    std::size_t m_root = 0;
};

// A quoted string's contents, with C's escapes undone.
core::Result<std::string> unquote(std::string_view text, std::size_t line) {
    const core::Error malformed{core::ErrorCode::ParseError,
                                std::format("Line {} needs a string in double quotes", line)};
    if (text.size() < 2 || text.front() != '"' || text.back() != '"') {
        return malformed;
    }
    std::string result;
    for (std::size_t index = 1; index + 1 < text.size(); ++index) {
        char c = text[index];
        if (c == '"') {
            return malformed;
        }
        if (c == '\\') {
            if (index + 2 >= text.size()) {
                return malformed;
            }
            switch (text[++index]) {
            case 'n':
                c = '\n';
                break;
            case 't':
                c = '\t';
                break;
            case 'r':
                c = '\r';
                break;
            case '"':
                c = '"';
                break;
            case '\\':
                c = '\\';
                break;
            default:
                return core::Error{core::ErrorCode::ParseError,
                                   std::format("Line {} has an escape gettext doesn't know", line)};
            }
        }
        result += c;
    }
    return result;
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

struct Entry {
    bool fuzzy = false;
    bool has_context = false;
    std::optional<std::string> id;
    std::vector<std::optional<std::string>> translations;
};

class PoFormat final : public CatalogFormat {
public:
    std::string_view file_extension() const override {
        return "po";
    }

    core::Result<Catalog> parse(std::string_view text) const override {
        std::vector<Entry> entries(1);
        // The string the next continuation line goes on; `ignored` for parts not kept.
        std::string* current = nullptr;
        std::string ignored;
        std::size_t line_number = 0;
        while (!text.empty()) {
            ++line_number;
            const std::size_t end = std::min(text.find('\n'), text.size());
            const std::string_view line = trim(text.substr(0, end));
            text.remove_prefix(std::min(end + 1, text.size()));
            if (line.empty()) {
                current = nullptr;
                continue;
            }
            Entry* entry = &entries.back();
            if (line.starts_with('#')) {
                // Comments come before an entry, so one after a translation starts the next.
                if (!entry->translations.empty()) {
                    entries.emplace_back();
                    entry = &entries.back();
                }
                if (line.starts_with("#,") && line.find("fuzzy") != std::string_view::npos) {
                    entry->fuzzy = true;
                }
                current = nullptr;
                continue;
            }
            if (line.starts_with('"')) {
                if (current == nullptr) {
                    return core::Error{core::ErrorCode::ParseError,
                                       std::format("Line {} continues nothing", line_number)};
                }
                core::Result<std::string> more = unquote(line, line_number);
                if (!more.has_value()) {
                    return more.error();
                }
                *current += more.value();
                continue;
            }
            const std::size_t space = line.find_first_of(" \t");
            const std::string_view keyword = line.substr(0, space);
            const std::string_view rest =
                space == std::string_view::npos ? std::string_view{} : trim(line.substr(space));
            core::Result<std::string> value = unquote(rest, line_number);
            if (!value.has_value()) {
                return value.error();
            }
            // A msgctxt or msgid after a translation starts the next entry.
            if ((keyword == "msgctxt" || keyword == "msgid") && !entry->translations.empty()) {
                entries.emplace_back();
                entry = &entries.back();
            }
            if (keyword == "msgctxt") {
                entry->has_context = true;
                current = &ignored;
            } else if (keyword == "msgid") {
                entry->id = std::move(value).value();
                current = &*entry->id;
            } else if (keyword == "msgid_plural") {
                current = &ignored;
            } else if (keyword == "msgstr" || keyword.starts_with("msgstr[")) {
                std::size_t index = 0;
                if (keyword != "msgstr") {
                    const std::string_view number = keyword.substr(7, keyword.size() - 8);
                    if (!keyword.ends_with(']') || number.empty() ||
                        number.find_first_not_of("0123456789") != std::string_view::npos ||
                        number.size() > 2) {
                        return core::Error{
                            core::ErrorCode::ParseError,
                            std::format("Line {} has a bad plural index", line_number)};
                    }
                    for (const char digit : number) {
                        index = index * 10 + static_cast<std::size_t>(digit - '0');
                    }
                }
                if (!entry->id.has_value()) {
                    return core::Error{core::ErrorCode::ParseError,
                                       std::format("Line {} translates no msgid", line_number)};
                }
                if (entry->translations.size() <= index) {
                    entry->translations.resize(index + 1);
                }
                entry->translations[index] = std::move(value).value();
                current = &*entry->translations[index];
            } else {
                return core::Error{core::ErrorCode::ParseError,
                                   std::format("Line {} starts with '{}', which gettext doesn't "
                                               "know",
                                               line_number, keyword)};
            }
        }

        Catalog catalog;
        std::optional<PluralRule> rule;
        for (Entry& entry : entries) {
            if (!entry.id.has_value() || entry.translations.empty()) {
                continue;
            }
            if (entry.id->empty()) {
                if (!entry.has_context && entry.translations[0].has_value()) {
                    core::Result<std::optional<PluralRule>> header =
                        read_header(*entry.translations[0]);
                    if (!header.has_value()) {
                        return header.error();
                    }
                    rule = std::move(header).value();
                }
                continue;
            }
            if (entry.fuzzy || entry.has_context) {
                continue;
            }
            std::vector<std::string> forms;
            bool complete = true;
            for (std::optional<std::string>& form : entry.translations) {
                if (!form.has_value() || form->empty()) {
                    complete = false;
                    break;
                }
                forms.push_back(std::move(*form));
            }
            if (complete) {
                catalog.messages[*entry.id] = std::move(forms);
            }
        }
        if (rule.has_value()) {
            catalog.plural_form = [rule = std::move(*rule)](std::uint64_t count) {
                return static_cast<std::size_t>(rule.evaluate(count));
            };
        } else {
            catalog.plural_form = [](std::uint64_t count) -> std::size_t {
                return count != 1 ? 1 : 0;
            };
        }
        return catalog;
    }

private:
    // The plural rule in the header's "Plural-Forms: nplurals=N; plural=EXPR;" line, if any.
    static core::Result<std::optional<PluralRule>> read_header(std::string_view header) {
        constexpr std::string_view k_field = "Plural-Forms:";
        const std::size_t field = header.find(k_field);
        if (field == std::string_view::npos) {
            return std::optional<PluralRule>{};
        }
        std::string_view line = header.substr(field + k_field.size());
        line = line.substr(0, std::min(line.find('\n'), line.size()));
        const std::size_t plural = line.find("plural=");
        if (plural == std::string_view::npos) {
            return core::Error{core::ErrorCode::ParseError, "Plural-Forms has no plural="};
        }
        std::string_view expression = trim(line.substr(plural + 7));
        if (expression.ends_with(';')) {
            expression.remove_suffix(1);
        }
        core::Result<PluralRule> rule = PluralRule::parse(expression);
        if (!rule.has_value()) {
            return rule.error();
        }
        return std::optional<PluralRule>{std::move(rule).value()};
    }
};

core::Result<std::unique_ptr<CatalogFormat>> create(const core::Config& /*config*/) {
    return std::unique_ptr<CatalogFormat>{std::make_unique<PoFormat>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_localization_po(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<CatalogFormat>{.name = "po", .create = &create});
}

} // namespace dream::modules
