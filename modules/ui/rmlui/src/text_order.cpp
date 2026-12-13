#include "text_order.h"

#include <SheenBidi/SheenBidi.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <vector>

namespace dream::modules {
namespace {

constexpr char32_t k_tatweel = 0x0640;
constexpr char32_t k_lam = 0x0644;
constexpr char32_t k_alef_maksura = 0x0649;
constexpr char32_t k_zero_width_joiner = 0x200D;

// A letter's presentation forms, which Unicode lists in the order isolated, final, initial,
// medial. Letters with two don't join the next one.
struct ArabicLetter {
    char32_t letter;
    char32_t isolated;
    std::uint8_t forms;
};

// Sorted by letter. Letters Unicode gives no such forms, as some of Sorani Kurdish's, stay as
// they are, apart from their neighbors.
constexpr std::array k_arabic_letters = std::to_array<ArabicLetter>({
    {0x0621, 0xFE80, 1}, {0x0622, 0xFE81, 2}, {0x0623, 0xFE83, 2}, {0x0624, 0xFE85, 2},
    {0x0625, 0xFE87, 2}, {0x0626, 0xFE89, 4}, {0x0627, 0xFE8D, 2}, {0x0628, 0xFE8F, 4},
    {0x0629, 0xFE93, 2}, {0x062A, 0xFE95, 4}, {0x062B, 0xFE99, 4}, {0x062C, 0xFE9D, 4},
    {0x062D, 0xFEA1, 4}, {0x062E, 0xFEA5, 4}, {0x062F, 0xFEA9, 2}, {0x0630, 0xFEAB, 2},
    {0x0631, 0xFEAD, 2}, {0x0632, 0xFEAF, 2}, {0x0633, 0xFEB1, 4}, {0x0634, 0xFEB5, 4},
    {0x0635, 0xFEB9, 4}, {0x0636, 0xFEBD, 4}, {0x0637, 0xFEC1, 4}, {0x0638, 0xFEC5, 4},
    {0x0639, 0xFEC9, 4}, {0x063A, 0xFECD, 4}, {0x0641, 0xFED1, 4}, {0x0642, 0xFED5, 4},
    {0x0643, 0xFED9, 4}, {0x0644, 0xFEDD, 4}, {0x0645, 0xFEE1, 4}, {0x0646, 0xFEE5, 4},
    {0x0647, 0xFEE9, 4}, {0x0648, 0xFEED, 2}, {0x0649, 0xFEEF, 4}, {0x064A, 0xFEF1, 4},
    {0x0671, 0xFB50, 2}, {0x0679, 0xFB66, 4}, {0x067A, 0xFB5E, 4}, {0x067B, 0xFB52, 4},
    {0x067E, 0xFB56, 4}, {0x067F, 0xFB62, 4}, {0x0680, 0xFB5A, 4}, {0x0683, 0xFB76, 4},
    {0x0684, 0xFB72, 4}, {0x0686, 0xFB7A, 4}, {0x0687, 0xFB7E, 4}, {0x0688, 0xFB88, 2},
    {0x068C, 0xFB84, 2}, {0x068D, 0xFB82, 2}, {0x068E, 0xFB86, 2}, {0x0691, 0xFB8C, 2},
    {0x0698, 0xFB8A, 2}, {0x06A4, 0xFB6A, 4}, {0x06A6, 0xFB6E, 4}, {0x06A9, 0xFB8E, 4},
    {0x06AD, 0xFBD3, 4}, {0x06AF, 0xFB92, 4}, {0x06B1, 0xFB9A, 4}, {0x06B3, 0xFB96, 4},
    {0x06BA, 0xFB9E, 2}, {0x06BB, 0xFBA0, 4}, {0x06BE, 0xFBAA, 4}, {0x06C0, 0xFBA4, 2},
    {0x06C1, 0xFBA6, 4}, {0x06C5, 0xFBE0, 2}, {0x06C6, 0xFBD9, 2}, {0x06C7, 0xFBD7, 2},
    {0x06C8, 0xFBDB, 2}, {0x06C9, 0xFBE2, 2}, {0x06CB, 0xFBDE, 2}, {0x06CC, 0xFBFC, 4},
    {0x06D0, 0xFBE4, 4}, {0x06D2, 0xFBAE, 2}, {0x06D3, 0xFBB0, 2},
});
static_assert(std::ranges::is_sorted(k_arabic_letters, {}, &ArabicLetter::letter));

const ArabicLetter* find_letter(char32_t code) noexcept {
    // An iterator, which only some standard libraries make a pointer.
    const auto found = std::ranges::lower_bound(k_arabic_letters, code, {}, &ArabicLetter::letter);
    return found != k_arabic_letters.end() && found->letter == code ? &*found : nullptr;
}

bool is_mark(char32_t code) noexcept {
    const SBGeneralCategory category = SBCodepointGetGeneralCategory(code);
    return category == SBGeneralCategoryMN || category == SBGeneralCategoryME;
}

bool joins_both_sides(char32_t code) noexcept {
    return code == k_tatweel || code == k_zero_width_joiner;
}

bool joins_next(char32_t code) noexcept {
    const ArabicLetter* const letter = find_letter(code);
    return joins_both_sides(code) || (letter != nullptr && letter->forms == 4);
}

bool joins_previous(char32_t code) noexcept {
    const ArabicLetter* const letter = find_letter(code);
    return joins_both_sides(code) || (letter != nullptr && letter->forms >= 2);
}

// Lam and alef are always written as one shape: its isolated form, or 0 for another letter.
char32_t lam_with(char32_t alef) noexcept {
    switch (alef) {
    case 0x0622:
        return 0xFEF5;
    case 0x0623:
        return 0xFEF7;
    case 0x0625:
        return 0xFEF9;
    case 0x0627:
        return 0xFEFB;
    default:
        return 0;
    }
}

// Characters that only direct the order or the joining, which fonts may draw as boxes.
bool is_control(char32_t code) noexcept {
    return code == 0x061C || (code >= 0x200C && code <= 0x200F) ||
           (code >= 0x202A && code <= 0x202E) || (code >= 0x2066 && code <= 0x2069);
}

std::u32string decode(std::string_view text) {
    const SBCodepointSequence sequence{SBStringEncodingUTF8, text.data(), text.size()};
    std::u32string codes;
    codes.reserve(text.size());
    SBUInteger index = 0;
    while (index < text.size()) {
        codes += static_cast<char32_t>(SBCodepointSequenceGetCodepointAt(&sequence, &index));
    }
    return codes;
}

void append(std::string& text, char32_t code) {
    const auto add = [&text](char32_t byte) { text += static_cast<char>(byte); };
    if (code < 0x80) {
        add(code);
    } else if (code < 0x800) {
        add(0xC0 | (code >> 6));
        add(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        add(0xE0 | (code >> 12));
        add(0x80 | ((code >> 6) & 0x3F));
        add(0x80 | (code & 0x3F));
    } else {
        add(0xF0 | (code >> 18));
        add(0x80 | ((code >> 12) & 0x3F));
        add(0x80 | ((code >> 6) & 0x3F));
        add(0x80 | (code & 0x3F));
    }
}

// Gives each Arabic letter the shape its neighbors make it take. Marks, such as vowels, don't
// come between letters.
std::u32string join_arabic(const std::u32string& text) {
    std::u32string joined;
    joined.reserve(text.size());
    bool previous_joins = false;
    const auto next_letter = [&text](std::size_t index) {
        ++index;
        while (index < text.size() && is_mark(text[index])) {
            ++index;
        }
        return index;
    };
    for (std::size_t index = 0; index < text.size(); ++index) {
        const char32_t code = text[index];
        if (is_mark(code)) {
            joined += code;
            continue;
        }
        const ArabicLetter* const letter = find_letter(code);
        if (letter == nullptr) {
            joined += code;
            previous_joins = joins_both_sides(code);
            continue;
        }
        const bool after = previous_joins && letter->forms >= 2;
        const std::size_t next = next_letter(index);
        if (code == k_lam && next < text.size()) {
            if (const char32_t pair = lam_with(text[next]); pair != 0) {
                joined += pair + (after ? 1 : 0);
                // The lam's marks, then the alef's, which the loop adds.
                joined.append(text, index + 1, next - index - 1);
                index = next;
                previous_joins = false;
                continue;
            }
        }
        const bool before = joins_next(code) && next < text.size() && joins_previous(text[next]);
        if (code == k_alef_maksura && before) {
            // Its forms before another letter were added to Unicode apart from the others.
            joined += after ? 0xFBE9 : 0xFBE8;
        } else {
            joined += letter->isolated + (before ? (after ? 3 : 2) : (after ? 1 : 0));
        }
        previous_joins = joins_next(code);
    }
    return joined;
}

template <auto Release> struct Releaser {
    template <typename Type> void operator()(Type* object) const noexcept {
        Release(object);
    }
};
template <typename Ref, auto Release> using Owned =
    std::unique_ptr<std::remove_pointer_t<Ref>, Releaser<Release>>;

// Adds a run as it is drawn. Right to left, the last character comes first, with its marks still
// after it, which is where fonts expect them.
void append_run(std::string& line, std::u32string_view run, bool right_to_left) {
    const auto add = [&line](char32_t code) {
        if (!is_control(code)) {
            append(line, code);
        }
    };
    if (!right_to_left) {
        std::ranges::for_each(run, add);
        return;
    }
    std::size_t end = run.size();
    while (end > 0) {
        std::size_t start = end - 1;
        while (start > 0 && is_mark(run[start])) {
            --start;
        }
        const SBCodepoint mirrored = SBCodepointGetMirror(run[start]);
        add(mirrored != 0 ? static_cast<char32_t>(mirrored) : run[start]);
        std::ranges::for_each(run.substr(start + 1, end - start - 1), add);
        end = start;
    }
}

} // namespace

bool needs_display_order(std::string_view line, TextDirection direction) noexcept {
    if (direction == TextDirection::RightToLeft) {
        return !line.empty();
    }
    // The scripts written right to left start at U+0590, whose first byte in UTF-8 is 0xD6, and
    // the marks that direct the order are in U+2000 to U+2FFF, at 0xE2. What else this lets
    // through, such as Japanese, only takes the longer way to the same line.
    return std::ranges::any_of(line,
                               [](char byte) { return static_cast<unsigned char>(byte) >= 0xD6; });
}

std::string display_order(std::string_view line, TextDirection direction) {
    const std::u32string text = join_arabic(decode(line));
    std::string shown;
    shown.reserve(line.size() + line.size() / 2);

    const SBCodepointSequence sequence{SBStringEncodingUTF32, text.data(), text.size()};
    const Owned<SBAlgorithmRef, SBAlgorithmRelease> algorithm(SBAlgorithmCreate(&sequence));
    const SBLevel base = direction == TextDirection::Auto          ? SBLevelDefaultLTR
                         : direction == TextDirection::RightToLeft ? SBLevel{1}
                                                                   : SBLevel{0};
    // One paragraph, unless a separator is left in the line.
    std::size_t offset = 0;
    while (algorithm != nullptr && offset < text.size()) {
        const Owned<SBParagraphRef, SBParagraphRelease> paragraph(
            SBAlgorithmCreateParagraph(algorithm.get(), offset, text.size() - offset, base));
        if (paragraph == nullptr) {
            break;
        }
        const std::size_t length = SBParagraphGetLength(paragraph.get());
        const Owned<SBLineRef, SBLineRelease> ordered(
            SBParagraphCreateLine(paragraph.get(), offset, length));
        if (ordered == nullptr || length == 0) {
            break;
        }
        const SBRun* const runs = SBLineGetRunsPtr(ordered.get());
        for (std::size_t index = 0; index < SBLineGetRunCount(ordered.get()); ++index) {
            append_run(shown,
                       std::u32string_view(text).substr(runs[index].offset, runs[index].length),
                       runs[index].level % 2 == 1);
        }
        offset += length;
    }
    // Out of memory, the text as it is stored is better than none.
    append_run(shown, std::u32string_view(text).substr(std::min(offset, text.size())), false);
    return shown;
}

} // namespace dream::modules
