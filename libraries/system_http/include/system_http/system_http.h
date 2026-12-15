#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace system_http {

struct Request {
    std::string_view url;
    // Name and value of each header, such as {"Content-Type", "application/json"}.
    std::span<const std::pair<std::string, std::string>> headers;
    std::span<const std::byte> body;
    // How long to wait for the server, for connecting and for its answer each.
    std::uint32_t timeout_seconds = 20;
};

struct Response {
    // The HTTP status, such as 200.
    int status = 0;
    // The answer, up to 64 KB.
    std::string body;
};

// Sends an HTTP or HTTPS POST request and waits for the answer, with the system's own HTTP
// client: WinHTTP on Windows, the system's libcurl on Linux, loaded when first needed, and
// NSURLSession on Macs and iPhones. May be called from any thread. Returns false, with what went
// wrong in `error`, when no answer came; an answer with a failure status is still an answer.
// Elsewhere, as on Android, whose client is Java's, it always fails.
[[nodiscard]] bool post(const Request& request, Response& response, std::string& error);

} // namespace system_http
