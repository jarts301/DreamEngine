// Saves, which players pass to each other: both of a slot's copies, with the checksum that lets
// each be read put before it.
#include "fuzz.h"

#include "dream/core/user_files.h"
#include "dream/save_storage/save_storage.h"

#include <format>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_save_storage_local_files(core::ModuleRegistry& registry);
}

using namespace dream;

namespace {

std::uint32_t crc32(std::string_view text) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char byte : text) {
        crc ^= static_cast<std::uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1U) != 0 ? 0xEDB88320U ^ (crc >> 1U) : crc >> 1U;
        }
    }
    return ~crc;
}

} // namespace

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text = fuzz::as_text(std::as_bytes(std::span(data, size)));
    std::string file(text);
    if (!text.starts_with("dreamsave1 ")) {
        file = std::format("dreamsave1 {:08x}\n{}", crc32(text), text);
    }
    const auto storage = fuzz::make_module<save_storage::SaveStorage>(
        modules::register_save_storage_local_files, "local_files");
    const core::UserFiles files{
        .read = [&](std::string_view) -> core::Result<std::string> { return file; },
        .write = [](std::string_view, std::string_view) -> core::Result<void> { return {}; }};
    if (storage->start(files).has_value()) {
        static_cast<void>(storage->read("slot"));
        static_cast<void>(storage->write("slot", 1, "data", "description"));
    }
    return 0;
}
