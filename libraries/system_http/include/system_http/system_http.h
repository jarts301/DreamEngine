#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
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

// WebSockets (RFC 6455, ADR 0133) ----------------------------------------------------------------

struct SocketRequest {
    // ws:// or wss://, as "wss://nakama.example.com/ws?token=...". http:// and https:// are taken
    // as ws:// and wss://.
    std::string_view url;
    // Name and value of each header sent with the opening request.
    std::span<const std::pair<std::string, std::string>> headers;
    // How long to wait for the server while opening it. Once open, a connection the server is
    // silent on for 60 seconds counts as broken where the library frames the messages itself.
    std::uint32_t timeout_seconds = 20;
};

// A WebSocket's text messages, each way. Pings are answered without the game seeing them.
class WebSocket {
public:
    WebSocket() = default;
    virtual ~WebSocket() = default;
    WebSocket(const WebSocket&) = delete;
    WebSocket& operator=(const WebSocket&) = delete;

    // Sends one text message. From any thread, though not from two at once.
    [[nodiscard]] virtual bool send_text(std::string_view text, std::string& error) = 0;
    // Waits for the next message, up to 1 MB. False once the socket closed or broke, with why in
    // `error`. From one thread at a time.
    [[nodiscard]] virtual bool receive(std::string& message, std::string& error) = 0;
    // Closes the socket, from any thread, which ends a receive that is waiting.
    virtual void close() = 0;
};

// Opens a WebSocket with the system's own client: WinHTTP's on Windows, NSURLSession's on Macs
// and iPhones, and on Linux the library's own messages over the system's libcurl, which opens the
// connection and its TLS. Waits until it is open. Null, with why in `error`, when it couldn't be;
// always on Android, where the platform opens the connection and calls websocket_over.
[[nodiscard]] std::unique_ptr<WebSocket> open_websocket(const SocketRequest& request,
                                                        std::string& error);

// A WebSocket's URL in parts.
struct SocketUrl {
    bool secure = false;
    // Without brackets, for an IPv6 address.
    std::string host;
    std::uint16_t port = 0;
    // The path and query, as "/ws?token=...".
    std::string target;
};

// A URL as messages show it: without its query, fragment, user name and password, which may hold a
// player's session or a server's key (ADR 0139). For every message that names a URL.
[[nodiscard]] std::string shown_url(std::string_view url);

// Splits a ws://, wss://, http:// or https:// URL. False, with why in `error`, for anything else.
[[nodiscard]] bool parse_socket_url(std::string_view url, SocketUrl& parts, std::string& error);

// A connection's bytes, for a system whose WebSocket the library frames itself.
class Stream {
public:
    Stream() = default;
    virtual ~Stream() = default;
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;

    // Sends all of `bytes`. False when the connection broke.
    [[nodiscard]] virtual bool write(std::span<const std::byte> bytes) = 0;
    // Waits for some bytes, and gives how many it put in `bytes`: 0 once the connection closed,
    // broke or was silent for `silence_seconds`.
    [[nodiscard]] virtual std::size_t read(std::span<std::byte> bytes,
                                           std::uint32_t silence_seconds) = 0;
    // Closes the connection, from any thread, which ends a read that is waiting.
    virtual void close() = 0;
};

// The Sec-WebSocket-Accept a server answers an opening's Sec-WebSocket-Key with.
[[nodiscard]] std::string websocket_accept(std::string_view key);

// Opens a WebSocket over a connection already made to the URL's host: sends the opening request
// and checks the server's answer. The connection is the socket's from then on.
[[nodiscard]] std::unique_ptr<WebSocket>
websocket_over(std::unique_ptr<Stream> stream, const SocketRequest& request, std::string& error);

} // namespace system_http
