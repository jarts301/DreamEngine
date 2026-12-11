// Saves kept in the game's user folder (ADR 0097), safe from writes cut short. Each slot has two
// files, written in turn, so writing never touches the latest good copy:
//
//     user:/saves/<slot>.a.sav
//     user:/saves/<slot>.b.sav
//
// Each starts with a line "dreamsave1 <checksum>", then the rest, which the checksum (CRC-32)
// covers: a line "<sequence> <version> <saved_at> <size>", a line with the description, and the
// data. Reading takes the good copy with the highest sequence; a copy that is missing a part, or
// whose checksum doesn't match, is damaged and passed over. The platform already writes through a
// temporary file; the two copies also cover what that can't, such as a file left empty when the
// power is cut before the system wrote it out.

#include "dream/core/module_registry.h"
#include "dream/save_storage/save_storage.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dream::modules {
namespace {

using namespace save_storage;

constexpr std::string_view k_magic = "dreamsave1";
constexpr std::size_t k_max_name = 64;

constexpr std::array<std::uint32_t, 256> make_crc_table() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t index = 0; index < 256; ++index) {
        std::uint32_t value = index;
        for (int bit = 0; bit < 8; ++bit) {
            value = (value & 1U) != 0 ? 0xEDB88320U ^ (value >> 1U) : value >> 1U;
        }
        table[index] = value;
    }
    return table;
}

constexpr std::array<std::uint32_t, 256> k_crc_table = make_crc_table();

std::uint32_t crc32(std::string_view bytes) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char byte : bytes) {
        crc = k_crc_table[(crc ^ static_cast<std::uint8_t>(byte)) & 0xFFU] ^ (crc >> 8U);
    }
    return crc ^ 0xFFFFFFFFU;
}

[[nodiscard]] bool valid_name(std::string_view name) {
    return !name.empty() && name.size() <= k_max_name && std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-';
    });
}

template <typename Number>
std::optional<Number> parse_number(std::string_view text, int base = 10) {
    Number number{};
    const auto [last, error] =
        std::from_chars(text.data(), text.data() + text.size(), number, base);
    if (error != std::errc{} || last != text.data() + text.size()) {
        return std::nullopt;
    }
    return number;
}

// Splits off the text up to `separator`, or nothing when there is none.
std::optional<std::string_view> take_until(std::string_view& rest, char separator) {
    const std::size_t end = rest.find(separator);
    if (end == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view part = rest.substr(0, end);
    rest.remove_prefix(end + 1);
    return part;
}

struct Copy {
    std::uint64_t sequence = 0;
    Save save;
};

enum class CopyState { Missing, Damaged, Good };

struct ReadCopy {
    CopyState state = CopyState::Missing;
    Copy copy;
};

ReadCopy parse_copy(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const ReadCopy damaged{.state = CopyState::Damaged};
    std::string_view rest = text;
    const std::optional<std::string_view> magic = take_until(rest, ' ');
    const std::optional<std::string_view> checksum = take_until(rest, '\n');
    if (magic != k_magic || !checksum.has_value()) {
        return damaged;
    }
    const std::optional<std::uint32_t> expected = parse_number<std::uint32_t>(*checksum, 16);
    if (!expected.has_value() || *expected != crc32(rest)) {
        return damaged;
    }
    const std::optional<std::string_view> sequence = take_until(rest, ' ');
    const std::optional<std::string_view> version = take_until(rest, ' ');
    const std::optional<std::string_view> saved_at = take_until(rest, ' ');
    const std::optional<std::string_view> size = take_until(rest, '\n');
    const std::optional<std::string_view> description = take_until(rest, '\n');
    if (!sequence || !version || !saved_at || !size || !description) {
        return damaged;
    }
    const auto sequence_number = parse_number<std::uint64_t>(*sequence);
    const auto version_number = parse_number<std::uint32_t>(*version);
    const auto saved_at_number = parse_number<std::int64_t>(*saved_at);
    const auto size_number = parse_number<std::uint64_t>(*size);
    if (!sequence_number || !version_number || !saved_at_number || !size_number ||
        *size_number != rest.size()) {
        return damaged;
    }
    return ReadCopy{.state = CopyState::Good,
                    .copy =
                        Copy{.sequence = *sequence_number,
                             .save = Save{.info = SaveInfo{.version = *version_number,
                                                           .description = std::string(*description),
                                                           .saved_at = *saved_at_number},
                                          .data = std::string(rest)}}};
}

class LocalFilesStorage final : public SaveStorage {
public:
    core::Result<void> start(const core::UserFiles& files) override {
        m_files = files;
        return {};
    }

    core::Result<void> write(std::string_view slot, std::uint32_t version, std::string_view data,
                             std::string_view description) override {
        if (const core::Result<void> checked = check(slot); !checked.has_value()) {
            return checked;
        }
        if (version == 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "Save versions start at 1"};
        }
        const core::Result<ReadCopy> read_a = read_copy(slot, 'a');
        const core::Result<ReadCopy> read_b = read_copy(slot, 'b');
        if (!read_a.has_value() || !read_b.has_value()) {
            return (read_a.has_value() ? read_b : read_a).error();
        }
        const ReadCopy& a = read_a.value();
        const ReadCopy& b = read_b.value();
        // Over the copy that isn't the latest good one, so that one stays as it is.
        const bool a_is_latest = a.state == CopyState::Good &&
                                 (b.state != CopyState::Good || a.copy.sequence >= b.copy.sequence);
        const std::uint64_t latest = std::max(a.state == CopyState::Good ? a.copy.sequence : 0,
                                              b.state == CopyState::Good ? b.copy.sequence : 0);

        std::string one_line(description);
        std::ranges::replace(one_line, '\n', ' ');
        std::ranges::replace(one_line, '\r', ' ');
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch());
        std::string body = std::format("{} {} {} {}\n{}\n", latest + 1, version, now.count(),
                                       data.size(), one_line);
        body += data;
        const std::string text = std::format("{} {:08x}\n", k_magic, crc32(body)) + body;
        return m_files.write(path(slot, a_is_latest ? 'b' : 'a'), text);
    }

    core::Result<Save> read(std::string_view slot) const override {
        if (const core::Result<void> checked = check(slot); !checked.has_value()) {
            return checked.error();
        }
        core::Result<ReadCopy> read_a = read_copy(slot, 'a');
        core::Result<ReadCopy> read_b = read_copy(slot, 'b');
        if (!read_a.has_value() || !read_b.has_value()) {
            return (read_a.has_value() ? read_b : read_a).error();
        }
        ReadCopy& a = read_a.value();
        ReadCopy& b = read_b.value();
        if (a.state != CopyState::Good && b.state != CopyState::Good) {
            if (a.state == CopyState::Damaged || b.state == CopyState::Damaged) {
                return core::Error{core::ErrorCode::ParseError,
                                   std::format("Every copy of the save '{}' is damaged", slot)};
            }
            return core::Error{core::ErrorCode::NotFound,
                               std::format("Nothing is saved in '{}'", slot)};
        }
        const bool use_a = a.state == CopyState::Good &&
                           (b.state != CopyState::Good || a.copy.sequence >= b.copy.sequence);
        Save save = std::move(use_a ? a.copy.save : b.copy.save);
        save.from_backup = (use_a ? b.state : a.state) == CopyState::Damaged;
        return save;
    }

    core::Result<void> remove(std::string_view slot) override {
        if (const core::Result<void> checked = check(slot); !checked.has_value()) {
            return checked;
        }
        // Emptied rather than deleted, which the user folder can't do; empty reads as missing.
        for (const char copy : {'a', 'b'}) {
            if (const core::Result<void> written = m_files.write(path(slot, copy), "");
                !written.has_value()) {
                return written;
            }
        }
        return {};
    }

private:
    [[nodiscard]] static std::string path(std::string_view slot, char copy) {
        return std::format("saves/{}.{}.sav", slot, copy);
    }

    [[nodiscard]] core::Result<void> check(std::string_view slot) const {
        if (!m_files.read || !m_files.write) {
            return core::Error{core::ErrorCode::IoError, "Save storage was not started"};
        }
        if (!valid_name(slot)) {
            return core::Error{
                core::ErrorCode::InvalidArgument,
                std::format("Save slot '{}' needs a name of letters, digits, '_' and '-', up to "
                            "{} characters",
                            slot, k_max_name)};
        }
        return {};
    }

    // Fails when the folder can't be read, which is not the same as a copy being missing or
    // damaged: writing then could go over the latest good copy.
    [[nodiscard]] core::Result<ReadCopy> read_copy(std::string_view slot, char copy) const {
        const core::Result<std::string> text = m_files.read(path(slot, copy));
        if (!text.has_value()) {
            if (text.error().code == core::ErrorCode::NotFound) {
                return ReadCopy{};
            }
            return text.error();
        }
        return parse_copy(text.value());
    }

    core::UserFiles m_files;
};

core::Result<std::unique_ptr<SaveStorage>> create(const core::Config& /*config*/) {
    return std::unique_ptr<SaveStorage>{std::make_unique<LocalFilesStorage>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_save_storage_local_files(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<SaveStorage>{.name = "local_files", .create = &create});
}

} // namespace dream::modules
