// Images in PNG, JPEG and the other formats the image reader takes.
#include "fuzz.h"

#include "dream/runtime/model.h"

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static_cast<void>(dream::runtime::decode_image(std::as_bytes(std::span(data, size))));
    return 0;
}
