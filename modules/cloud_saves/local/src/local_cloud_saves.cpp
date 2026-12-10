// Cloud saves kept in the game's user folder (ADR 0095), for games without a store's cloud, and to
// try a game's saves before it has one, conflicts included. The folder plays the cloud; each
// device the game runs on remembers which version of each slot it last loaded or saved, and saving
// over a version it hasn't seen is a conflict. Two devices are tried on one computer by giving
// them names, in two runs or two services over one folder:
//
//     [cloud_saves.local]
//     device = "laptop"       # "device" if unset.
//
// The files, all in user:/:
//   cloud_saves_local.txt                  The cloud's slots: a line "next N" with the next
//                                          version, then one line per slot: its name, version,
//                                          time, size and description.
//   cloud_saves_local_<slot>_<version>.bin A slot's data; older versions are emptied.
//   cloud_saves_local_seen_<device>.txt    The versions a device last loaded or saved, a line each.
//
// Results arrive at the next poll, as a store's would arrive later.

#include "dream/cloud_saves/cloud_saves.h"
#include "dream/core/config.h"
#include "dream/core/module_registry.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dream::modules {
namespace {

using namespace cloud_saves;

constexpr std::string_view k_index = "cloud_saves_local.txt";
constexpr std::size_t k_max_name = 64;

[[nodiscard]] bool valid_name(std::string_view name) {
    return !name.empty() && name.size() <= k_max_name && std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-';
    });
}

template <typename Number> std::optional<Number> parse_number(std::string_view text) {
    Number number{};
    const auto [last, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc{} || last != text.data() + text.size()) {
        return std::nullopt;
    }
    return number;
}

// Splits off the text up to the next space, or all of it.
std::string_view next_word(std::string_view& rest) {
    const std::size_t space = std::min(rest.find(' '), rest.size());
    const std::string_view word = rest.substr(0, space);
    rest.remove_prefix(std::min(space + 1, rest.size()));
    return word;
}

std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        lines.push_back(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return lines;
}

struct Stored {
    Slot info;
    std::uint64_t version = 0;
};

// The cloud's slots, as kept in the index.
struct Index {
    std::uint64_t next = 1;
    std::map<std::string, Stored, std::less<>> slots;
};

struct Pending {
    std::string data;
    std::string description;
};

class LocalCloudSaves final : public CloudSaveService {
public:
    explicit LocalCloudSaves(std::string device)
        : m_seen_file(std::format("cloud_saves_local_seen_{}.txt", device)) {}

    bool available() const override {
        return true;
    }

    core::Result<void> start(const core::UserFiles& files) override {
        m_files = files;
        core::Result<std::string> text = m_files.read(m_seen_file);
        if (!text.has_value()) {
            if (text.error().code == core::ErrorCode::NotFound) {
                return {};
            }
            return text.error();
        }
        for (std::string_view line : lines_of(text.value())) {
            const std::string_view slot = next_word(line);
            const std::optional<std::uint64_t> version = parse_number<std::uint64_t>(line);
            if (valid_name(slot) && version.has_value()) {
                m_seen[std::string(slot)] = *version;
            }
        }
        return {};
    }

    void request_list() override {
        core::Result<Index> index = read_index();
        if (!index.has_value()) {
            fail("", index.error().message);
            return;
        }
        Event event{.kind = EventKind::Listed};
        for (const auto& [name, stored] : index.value().slots) {
            event.slots.push_back(stored.info);
        }
        m_events.push_back(std::move(event));
    }

    void load(std::string_view slot) override {
        if (!check_name(slot)) {
            return;
        }
        core::Result<Index> index = read_index();
        if (!index.has_value()) {
            fail(slot, index.error().message);
            return;
        }
        const auto found = index.value().slots.find(slot);
        if (found == index.value().slots.end()) {
            m_events.push_back(Event{.kind = EventKind::Missing, .slot = std::string(slot)});
            return;
        }
        core::Result<std::string> data = m_files.read(data_file(slot, found->second.version));
        if (!data.has_value()) {
            fail(slot, data.error().message);
            return;
        }
        remember(slot, found->second.version);
        m_events.push_back(Event{.kind = EventKind::Loaded,
                                 .slot = std::string(slot),
                                 .info = found->second.info,
                                 .data = std::move(data).value()});
    }

    void save(std::string_view slot, std::string_view data, std::string_view description) override {
        if (!check_name(slot)) {
            return;
        }
        core::Result<Index> index = read_index();
        if (!index.has_value()) {
            fail(slot, index.error().message);
            return;
        }
        const auto found = index.value().slots.find(slot);
        const auto seen = m_seen.find(slot);
        if (found != index.value().slots.end() &&
            (seen == m_seen.end() || seen->second != found->second.version)) {
            core::Result<std::string> theirs = m_files.read(data_file(slot, found->second.version));
            if (!theirs.has_value()) {
                fail(slot, theirs.error().message);
                return;
            }
            m_pending[std::string(slot)] =
                Pending{.data = std::string(data), .description = std::string(description)};
            m_events.push_back(Event{.kind = EventKind::Conflict,
                                     .slot = std::string(slot),
                                     .info = found->second.info,
                                     .data = std::move(theirs).value()});
            return;
        }
        write_slot(index.value(), slot, data, description);
    }

    void resolve(std::string_view slot, Keep keep) override {
        const auto pending = m_pending.find(slot);
        if (pending == m_pending.end()) {
            fail(slot, std::format("Slot '{}' has no conflict to resolve", slot));
            return;
        }
        const Pending mine = std::move(pending->second);
        m_pending.erase(pending);
        if (keep == Keep::Theirs) {
            load(slot);
            return;
        }
        core::Result<Index> index = read_index();
        if (!index.has_value()) {
            fail(slot, index.error().message);
            return;
        }
        write_slot(index.value(), slot, mine.data, mine.description);
    }

    void remove(std::string_view slot) override {
        if (!check_name(slot)) {
            return;
        }
        core::Result<Index> index = read_index();
        if (!index.has_value()) {
            fail(slot, index.error().message);
            return;
        }
        m_pending.erase(std::string(slot));
        if (const auto found = index.value().slots.find(slot); found != index.value().slots.end()) {
            const std::uint64_t version = found->second.version;
            index.value().slots.erase(found);
            if (const core::Result<void> written = write_index(index.value());
                !written.has_value()) {
                fail(slot, written.error().message);
                return;
            }
            // Emptied rather than deleted, which the user folder can't do.
            (void)m_files.write(data_file(slot, version), "");
        }
        if (m_seen.erase(std::string(slot)) > 0) {
            (void)write_seen();
        }
        m_events.push_back(Event{.kind = EventKind::Removed, .slot = std::string(slot)});
    }

    void poll(std::vector<Event>& events) override {
        for (Event& event : m_events) {
            events.push_back(std::move(event));
        }
        m_events.clear();
    }

private:
    [[nodiscard]] static std::string data_file(std::string_view slot, std::uint64_t version) {
        return std::format("cloud_saves_local_{}_{}.bin", slot, version);
    }

    void fail(std::string_view slot, std::string message) {
        m_events.push_back(Event{
            .kind = EventKind::Failed, .slot = std::string(slot), .message = std::move(message)});
    }

    [[nodiscard]] bool check_name(std::string_view slot) {
        if (valid_name(slot)) {
            return true;
        }
        fail(slot, std::format("Slot '{}' needs a name of letters, digits, '_' and '-', up to {} "
                               "characters",
                               slot, k_max_name));
        return false;
    }

    // Read again for each request, since another device may have saved since.
    [[nodiscard]] core::Result<Index> read_index() const {
        if (!m_files.read) {
            return core::Error{core::ErrorCode::IoError, "Cloud saves were not started"};
        }
        Index index;
        core::Result<std::string> text = m_files.read(k_index);
        if (!text.has_value()) {
            if (text.error().code == core::ErrorCode::NotFound) {
                return index;
            }
            return text.error();
        }
        // A line that doesn't read is left out.
        for (std::string_view line : lines_of(text.value())) {
            const std::string_view first = next_word(line);
            // "next N" has one number; a slot named "next" has more after it.
            if (const std::optional<std::uint64_t> next = parse_number<std::uint64_t>(line);
                first == "next" && next.has_value()) {
                index.next = std::max(index.next, *next);
                continue;
            }
            const std::optional<std::uint64_t> version =
                parse_number<std::uint64_t>(next_word(line));
            const std::optional<std::int64_t> saved_at =
                parse_number<std::int64_t>(next_word(line));
            const std::optional<std::uint64_t> size = parse_number<std::uint64_t>(next_word(line));
            if (!valid_name(first) || !version.has_value() || !saved_at.has_value() ||
                !size.has_value()) {
                continue;
            }
            index.next = std::max(index.next, *version + 1);
            index.slots[std::string(first)] = Stored{.info = Slot{.name = std::string(first),
                                                                  .description = std::string(line),
                                                                  .saved_at = *saved_at,
                                                                  .size = *size},
                                                     .version = *version};
        }
        return index;
    }

    [[nodiscard]] core::Result<void> write_index(const Index& index) const {
        std::string text = std::format("next {}\n", index.next);
        for (const auto& [name, stored] : index.slots) {
            text += std::format("{} {} {} {} {}\n", name, stored.version, stored.info.saved_at,
                                stored.info.size, stored.info.description);
        }
        return m_files.write(k_index, text);
    }

    [[nodiscard]] core::Result<void> write_seen() const {
        std::string text;
        for (const auto& [slot, version] : m_seen) {
            text += std::format("{} {}\n", slot, version);
        }
        return m_files.write(m_seen_file, text);
    }

    // What this device last loaded or saved. If it can't be kept, the next run sees a conflict
    // that wasn't one, which asks the player but loses nothing.
    void remember(std::string_view slot, std::uint64_t version) {
        m_seen[std::string(slot)] = version;
        (void)write_seen();
    }

    void write_slot(Index& index, std::string_view slot, std::string_view data,
                    std::string_view description) {
        std::string one_line(description);
        std::ranges::replace(one_line, '\n', ' ');
        std::ranges::replace(one_line, '\r', ' ');
        const std::uint64_t version = index.next++;
        const auto found = index.slots.find(slot);
        const std::optional<std::uint64_t> before =
            found != index.slots.end() ? std::optional(found->second.version) : std::nullopt;
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch());
        const Stored stored{.info = Slot{.name = std::string(slot),
                                         .description = std::move(one_line),
                                         .saved_at = now.count(),
                                         .size = data.size()},
                            .version = version};
        // The data first, then the index that points at it: a failure between them leaves the
        // cloud as it was.
        if (const core::Result<void> written = m_files.write(data_file(slot, version), data);
            !written.has_value()) {
            fail(slot, written.error().message);
            return;
        }
        index.slots[std::string(slot)] = stored;
        if (const core::Result<void> written = write_index(index); !written.has_value()) {
            (void)m_files.write(data_file(slot, version), "");
            fail(slot, written.error().message);
            return;
        }
        if (before.has_value()) {
            (void)m_files.write(data_file(slot, *before), "");
        }
        remember(slot, version);
        m_events.push_back(
            Event{.kind = EventKind::Saved, .slot = std::string(slot), .info = stored.info});
    }

    std::string m_seen_file;
    core::UserFiles m_files;
    std::map<std::string, std::uint64_t, std::less<>> m_seen;
    std::map<std::string, Pending, std::less<>> m_pending;
    std::vector<Event> m_events;
};

core::Result<std::unique_ptr<CloudSaveService>> create(const core::Config& config) {
    std::string_view device = "device";
    if (config.contains("cloud_saves.local.device")) {
        const std::optional<std::string_view> named = config.get_string("cloud_saves.local.device");
        if (!named.has_value() || !valid_name(*named)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'cloud_saves.local.device' must be a name of letters, "
                               "digits, '_' and '-'"};
        }
        device = *named;
    }
    return std::unique_ptr<CloudSaveService>{
        std::make_unique<LocalCloudSaves>(std::string(device))};
}

} // namespace

[[nodiscard]] core::Result<void> register_cloud_saves_local(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<CloudSaveService>{.name = "local", .create = &create});
}

} // namespace dream::modules
