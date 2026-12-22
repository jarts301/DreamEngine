// Models: .glb files, their textures' files, and the cooked clips and levels of detail beside them.
#include "fuzz.h"

#include "dream/runtime/model.h"

#include <cstring>

using namespace dream;

namespace {

void write_u32(std::vector<std::byte>& file, std::size_t at, std::size_t value) {
    const auto number = static_cast<std::uint32_t>(value);
    std::memcpy(file.data() + at, &number, sizeof(number));
}

} // namespace

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const auto bytes = std::as_bytes(std::span(data, size));
    std::vector<std::byte> file(bytes.begin(), bytes.end());
    // A .glb says its own length, which any change of size makes wrong and the reader refuses at
    // once: with the first byte of its version field's upper half 0, as in real files, it is put
    // right, so what follows is reached.
    constexpr std::size_t k_header = 20;
    if (file.size() > k_header && file[7] == std::byte{0}) {
        write_u32(file, 8, file.size());
        std::uint32_t json = 0;
        std::memcpy(&json, file.data() + 12, sizeof(json));
        const std::size_t binary = k_header + std::size_t{json};
        if (binary + 8 <= file.size()) {
            write_u32(file, binary, file.size() - binary - 8);
        }
    }
    const runtime::ModelFileReader no_files =
        [](std::string_view) -> core::Result<std::vector<std::byte>> {
        return core::Error{core::ErrorCode::NotFound, "no file"};
    };
    core::Result<runtime::ModelData> model = runtime::parse_glb(file, no_files);
    if (model.has_value()) {
        static_cast<void>(runtime::rest_model_space(model.value().skeleton));
        static_cast<void>(runtime::read_clip_events(model.value(), fuzz::as_text(bytes)));
    }
    return 0;
}
