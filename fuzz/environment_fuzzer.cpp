// Environment maps: Radiance .hdr images.
#include "fuzz.h"

#include "dream/runtime/environment.h"

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static_cast<void>(dream::runtime::decode_hdr(std::as_bytes(std::span(data, size))));
    return 0;
}
