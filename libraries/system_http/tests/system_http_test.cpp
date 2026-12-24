#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "system_http/system_http.h"

#include <doctest/doctest.h>

#include <string>

// Requests that fail before reaching any server, so the tests need no network.

TEST_CASE("Text that isn't a URL fails with a message") {
    system_http::Response response;
    std::string error;
    CHECK_FALSE(system_http::post({.url = "not a url", .timeout_seconds = 2}, response, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Nothing listening fails with a message") {
    system_http::Response response;
    std::string error;
    // Port 9 on this machine, where nothing listens.
    CHECK_FALSE(system_http::post({.url = "http://127.0.0.1:9/", .timeout_seconds = 2}, response,
                                  error));
    CHECK_FALSE(error.empty());
}

// What a URL may hold that no message may show (ADR 0139).
TEST_CASE("A URL is shown without its query, fragment, user name and password") {
    using system_http::shown_url;
    CHECK(shown_url("wss://example.com/ws?token=secret") == "wss://example.com/ws");
    CHECK(shown_url("http://[::1]:7350?token=secret") == "http://[::1]:7350");
    CHECK(shown_url("https://example.com/a/b#secret") == "https://example.com/a/b");
    CHECK(shown_url("https://me:secret@example.com:81/a@b") == "https://example.com:81/a@b");
    CHECK(shown_url("me:secret@example.com/a?secret") == "example.com/a");
    CHECK(shown_url("not a url") == "not a url");
    CHECK(shown_url("https://") == "https://");
    CHECK(shown_url("").empty());
}

TEST_CASE("No message shows a URL's query") {
    const auto hidden = [](const std::string& error) {
        CAPTURE(error);
        CHECK_FALSE(error.empty());
        CHECK(error.find("secret") == std::string::npos);
    };
    for (const char* url : {"not a url?token=secret", "http://127.0.0.1:9/path?token=secret",
                            "http://me:secret@127.0.0.1:9/path"}) {
        system_http::Response response;
        std::string error;
        CHECK_FALSE(system_http::post({.url = url, .timeout_seconds = 2}, response, error));
        hidden(error);
    }
    for (const char* url : {"ftp://example.com?token=secret", "ws://:80/?token=secret",
                            "ws://example.com:99999/?token=secret", "ws://[::1/?token=secret",
                            "ws://[::1]x/?token=secret"}) {
        system_http::SocketUrl parts;
        std::string error;
        CHECK_FALSE(system_http::parse_socket_url(url, parts, error));
        hidden(error);
    }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    std::string error;
    CHECK(system_http::open_websocket(
              {.url = "ws://127.0.0.1:9/ws?token=secret", .timeout_seconds = 2}, error) == nullptr);
    hidden(error);
#endif
}

// WebSockets (ADR 0133): URLs, and the library's own framing against a server scripted here.

#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

TEST_CASE("WebSocket URLs are split into their parts") {
    system_http::SocketUrl parts;
    std::string error;
    REQUIRE(system_http::parse_socket_url("wss://nakama.example.com/ws?token=a.b.c", parts, error));
    CHECK(parts.secure);
    CHECK(parts.host == "nakama.example.com");
    CHECK(parts.port == 443);
    CHECK(parts.target == "/ws?token=a.b.c");

    REQUIRE(system_http::parse_socket_url("http://127.0.0.1:7350/ws", parts, error));
    CHECK_FALSE(parts.secure);
    CHECK(parts.port == 7350);

    REQUIRE(system_http::parse_socket_url("ws://[::1]:7350?x=1", parts, error));
    CHECK(parts.host == "::1");
    CHECK(parts.port == 7350);
    CHECK(parts.target == "/?x=1");

    REQUIRE(system_http::parse_socket_url("ws://example.com", parts, error));
    CHECK(parts.port == 80);
    CHECK(parts.target == "/");

    CHECK_FALSE(system_http::parse_socket_url("ftp://example.com", parts, error));
    CHECK_FALSE(system_http::parse_socket_url("ws://:80/", parts, error));
    CHECK_FALSE(system_http::parse_socket_url("ws://example.com:99999/", parts, error));
    CHECK_FALSE(system_http::parse_socket_url("ws://[::1/", parts, error));
}

TEST_CASE("A server's accept answer is RFC 6455's") {
    CHECK(system_http::websocket_accept("dGhlIHNhbXBsZSBub25jZQ==") ==
          "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

namespace {

std::vector<std::byte> bytes_of(std::string_view text) {
    const auto* begin = reinterpret_cast<const std::byte*>(text.data());
    return {begin, begin + text.size()};
}

// A server frame: never masked.
std::vector<std::byte> frame(std::uint8_t first, std::string_view payload) {
    std::vector<std::byte> out{std::byte{first}};
    if (payload.size() < 126) {
        out.push_back(std::byte{static_cast<std::uint8_t>(payload.size())});
    } else if (payload.size() <= 0xFFFF) {
        out.push_back(std::byte{126});
        out.push_back(std::byte{static_cast<std::uint8_t>(payload.size() >> 8)});
        out.push_back(std::byte{static_cast<std::uint8_t>(payload.size())});
    } else {
        out.push_back(std::byte{127});
        for (int i = 7; i >= 0; --i) {
            out.push_back(std::byte{
                static_cast<std::uint8_t>(static_cast<std::uint64_t>(payload.size()) >> (i * 8))});
        }
    }
    const std::vector<std::byte> body = bytes_of(payload);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

struct ClientFrame {
    std::uint8_t opcode = 0;
    bool final = false;
    bool masked = false;
    std::string payload;
};

// Both ends of a connection in memory: the server's side answers the opening as told, then gives
// what the test queues, a byte at a time when asked, so frames arrive split.
struct Wire {
    std::mutex lock;
    std::vector<std::byte> from_client;
    std::deque<std::byte> to_client;
    std::string answer_status = "101 Switching Protocols";
    bool wrong_accept = false;
    bool answered = false;
    bool one_byte_at_a_time = false;
    bool closed = false;

    void queue(const std::vector<std::byte>& bytes) {
        const std::lock_guard guard(lock);
        to_client.insert(to_client.end(), bytes.begin(), bytes.end());
    }

    std::string opening() {
        const std::lock_guard guard(lock);
        const std::string text(reinterpret_cast<const char*>(from_client.data()),
                               from_client.size());
        return text.substr(0, text.find("\r\n\r\n") + 4);
    }

    // The frames the client sent after its opening.
    std::vector<ClientFrame> frames() {
        const std::lock_guard guard(lock);
        const std::string text(reinterpret_cast<const char*>(from_client.data()),
                               from_client.size());
        std::size_t at = text.find("\r\n\r\n") + 4;
        std::vector<ClientFrame> found;
        while (at + 2 <= text.size()) {
            ClientFrame next;
            const auto first = static_cast<std::uint8_t>(text[at]);
            const auto second = static_cast<std::uint8_t>(text[at + 1]);
            next.final = (first & 0x80) != 0;
            next.opcode = first & 0x0F;
            next.masked = (second & 0x80) != 0;
            std::uint64_t size = second & 0x7F;
            at += 2;
            if (size == 126) {
                size = (static_cast<std::uint64_t>(static_cast<std::uint8_t>(text[at])) << 8) |
                       static_cast<std::uint8_t>(text[at + 1]);
                at += 2;
            } else if (size == 127) {
                size = 0;
                for (std::size_t i = 0; i < 8; ++i) {
                    size = (size << 8) | static_cast<std::uint8_t>(text[at + i]);
                }
                at += 8;
            }
            char mask[4] = {};
            if (next.masked) {
                std::memcpy(mask, text.data() + at, 4);
                at += 4;
            }
            for (std::uint64_t i = 0; i < size; ++i) {
                next.payload += static_cast<char>(text[at + i] ^ mask[i % 4]);
            }
            at += size;
            found.push_back(next);
        }
        return found;
    }
};

class WireStream final : public system_http::Stream {
public:
    explicit WireStream(std::shared_ptr<Wire> wire) : m_wire(std::move(wire)) {}

    bool write(std::span<const std::byte> bytes) override {
        const std::lock_guard guard(m_wire->lock);
        if (m_wire->closed) {
            return false;
        }
        m_wire->from_client.insert(m_wire->from_client.end(), bytes.begin(), bytes.end());
        if (!m_wire->answered) {
            const std::string text(reinterpret_cast<const char*>(m_wire->from_client.data()),
                                   m_wire->from_client.size());
            const std::size_t key_at = text.find("Sec-WebSocket-Key: ");
            if (key_at != std::string::npos && text.find("\r\n\r\n") != std::string::npos) {
                const std::size_t start = key_at + 19;
                const std::string key = text.substr(start, text.find("\r\n", start) - start);
                const std::string accept =
                    m_wire->wrong_accept ? "wrong" : system_http::websocket_accept(key);
                const std::vector<std::byte> answer = bytes_of(
                    "HTTP/1.1 " + m_wire->answer_status +
                    "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nsec-websocket-accept: " +
                    accept + "\r\n\r\n");
                m_wire->to_client.insert(m_wire->to_client.begin(), answer.begin(), answer.end());
                m_wire->answered = true;
            }
        }
        return true;
    }

    std::size_t read(std::span<std::byte> bytes, std::uint32_t /*silence_seconds*/) override {
        const std::lock_guard guard(m_wire->lock);
        if (m_wire->closed || m_wire->to_client.empty()) {
            return 0; // Nothing more: as a server gone silent.
        }
        const std::size_t count = std::min(
            m_wire->one_byte_at_a_time ? std::size_t{1} : bytes.size(), m_wire->to_client.size());
        for (std::size_t i = 0; i < count; ++i) {
            bytes[i] = m_wire->to_client.front();
            m_wire->to_client.pop_front();
        }
        return count;
    }

    void close() override {
        const std::lock_guard guard(m_wire->lock);
        m_wire->closed = true;
    }

private:
    std::shared_ptr<Wire> m_wire;
};

std::unique_ptr<system_http::WebSocket> open_on(const std::shared_ptr<Wire>& wire,
                                                std::string& error) {
    const std::pair<std::string, std::string> headers[] = {{"Authorization", "Bearer x"}};
    return system_http::websocket_over(
        std::make_unique<WireStream>(wire),
        {.url = "ws://example.com:7350/ws?token=secret", .headers = headers, .timeout_seconds = 2},
        error);
}

} // namespace

TEST_CASE("A WebSocket opens with RFC 6455's request, and passes text each way") {
    auto wire = std::make_shared<Wire>();
    // Frames that come with the answer to the opening are kept for the first receive.
    wire->queue(frame(0x81, "hello"));
    std::string error;
    const auto socket = open_on(wire, error);
    REQUIRE_MESSAGE(socket != nullptr, error);
    const std::string opening = wire->opening();
    CHECK(opening.starts_with("GET /ws?token=secret HTTP/1.1\r\n"));
    CHECK(opening.find("Host: example.com:7350\r\n") != std::string::npos);
    CHECK(opening.find("Upgrade: websocket\r\n") != std::string::npos);
    CHECK(opening.find("Sec-WebSocket-Version: 13\r\n") != std::string::npos);
    CHECK(opening.find("Authorization: Bearer x\r\n") != std::string::npos);

    std::string message;
    REQUIRE(socket->receive(message, error));
    CHECK(message == "hello");

    const std::string long_text(70000, 'x');
    REQUIRE(socket->send_text("hi", error));
    REQUIRE(socket->send_text(long_text, error));
    const auto sent = wire->frames();
    REQUIRE(sent.size() == 2);
    CHECK(sent[0].opcode == 1);
    CHECK(sent[0].final);
    CHECK(sent[0].masked);
    CHECK(sent[0].payload == "hi");
    CHECK(sent[1].payload == long_text);
}

TEST_CASE("A WebSocket joins a message's parts, answers pings, and takes split frames") {
    auto wire = std::make_shared<Wire>();
    wire->one_byte_at_a_time = true;
    std::string error;
    const auto socket = open_on(wire, error);
    REQUIRE(socket != nullptr);
    const std::string middle(300, 'm');
    wire->queue(frame(0x01, "first "));
    wire->queue(frame(0x89, "are you there")); // A ping between the parts.
    wire->queue(frame(0x00, middle));
    wire->queue(frame(0x80, " last"));
    wire->queue(frame(0x8A, "")); // A pong nobody asked for, ignored.
    wire->queue(frame(0x81, "next"));
    std::string message;
    REQUIRE(socket->receive(message, error));
    CHECK(message == "first " + middle + " last");
    REQUIRE(socket->receive(message, error));
    CHECK(message == "next");
    const auto sent = wire->frames();
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].opcode == 0xA);
    CHECK(sent[0].payload == "are you there");
}

TEST_CASE("A server's close ends the WebSocket, with its reason") {
    auto wire = std::make_shared<Wire>();
    std::string error;
    const auto socket = open_on(wire, error);
    REQUIRE(socket != nullptr);
    wire->queue(frame(0x88, std::string("\x03\xF0", 2) + "going away"));
    std::string message;
    CHECK_FALSE(socket->receive(message, error));
    CHECK(error.find("1008") != std::string::npos);
    CHECK(error.find("going away") != std::string::npos);
    std::string later;
    CHECK_FALSE(socket->send_text("too late", later));
}

TEST_CASE("A WebSocket closed here sends a close frame and stops") {
    auto wire = std::make_shared<Wire>();
    std::string error;
    const auto socket = open_on(wire, error);
    REQUIRE(socket != nullptr);
    socket->close();
    socket->close();
    const auto sent = wire->frames();
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].opcode == 0x8);
    CHECK(sent[0].payload == std::string("\x03\xE8", 2));
    std::string message;
    CHECK_FALSE(socket->receive(message, error));
}

TEST_CASE("Broken frames from a server end the WebSocket") {
    const std::vector<std::vector<std::byte>> broken = {
        frame(0xC1, "reserved bit"),
        frame(0x83, "unknown kind"),
        frame(0x80, "a part of nothing"),
        frame(0x09, "a ping in parts"),
        frame(0x89, std::string(126, 'p')),
        [] {
            std::vector<std::byte> masked = frame(0x81, "");
            masked[1] = std::byte{0x80}; // Masked, which a server's frames never are.
            return masked;
        }(),
        [] {
            std::vector<std::byte> huge = {std::byte{0x81}, std::byte{127}};
            for (int i = 0; i < 8; ++i) {
                huge.push_back(std::byte{i == 4 ? std::uint8_t{0x10} : std::uint8_t{0}});
            }
            return huge;
        }(),
    };
    for (const auto& bytes : broken) {
        auto wire = std::make_shared<Wire>();
        std::string error;
        const auto socket = open_on(wire, error);
        REQUIRE(socket != nullptr);
        wire->queue(bytes);
        std::string message;
        CHECK_FALSE(socket->receive(message, error));
        CHECK_FALSE(error.empty());
    }
    // A text frame inside another message.
    auto wire = std::make_shared<Wire>();
    std::string error;
    const auto socket = open_on(wire, error);
    REQUIRE(socket != nullptr);
    wire->queue(frame(0x01, "begun"));
    wire->queue(frame(0x81, "again"));
    std::string message;
    CHECK_FALSE(socket->receive(message, error));
}

TEST_CASE("A WebSocket isn't opened when the server refuses or answers wrongly") {
    {
        auto wire = std::make_shared<Wire>();
        wire->answer_status = "401 Unauthorized";
        std::string error;
        CHECK(open_on(wire, error) == nullptr);
        CHECK(error.find("401") != std::string::npos);
        CHECK(error.find("secret") == std::string::npos);
        CHECK(wire->closed);
    }
    {
        auto wire = std::make_shared<Wire>();
        wire->wrong_accept = true;
        std::string error;
        CHECK(open_on(wire, error) == nullptr);
        CHECK(error.find("example.com:7350/ws'") != std::string::npos);
        CHECK(error.find("secret") == std::string::npos);
        CHECK(wire->closed);
    }
}

TEST_CASE("Nothing listening fails to open a WebSocket, with a message") {
    std::string error;
    const auto socket =
        system_http::open_websocket({.url = "ws://127.0.0.1:9/ws", .timeout_seconds = 2}, error);
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    CHECK(socket == nullptr);
    CHECK_FALSE(error.empty());
#endif
}

#include <chrono>
#include <cstdlib>
#include <thread>

namespace {

std::string environment(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) {
        return {};
    }
    std::string text(value);
    std::free(value);
    return text;
#else
    const char* const value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string(value);
#endif
}

} // namespace

// Against a real WebSocket server that echoes text, when DREAM_TEST_WEBSOCKET_URL names one: the
// system's own client, opened, echoed through, and closed from another thread while it waits.
TEST_CASE("The system's WebSocket passes text through an echoing server") {
    const std::string url = environment("DREAM_TEST_WEBSOCKET_URL");
    if (url.empty()) {
        return;
    }
    std::string error;
    const auto socket = system_http::open_websocket({.url = url, .timeout_seconds = 5}, error);
    REQUIRE_MESSAGE(socket != nullptr, error);
    const std::string long_text(100000, 'z');
    for (const std::string& text : {std::string("hello"), long_text}) {
        REQUIRE_MESSAGE(socket->send_text(text, error), error);
        std::string echoed;
        REQUIRE_MESSAGE(socket->receive(echoed, error), error);
        CHECK(echoed == text);
    }
    std::thread closer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        socket->close();
    });
    std::string never;
    CHECK_FALSE(socket->receive(never, error));
    closer.join();

    const auto closed = system_http::open_websocket({.url = url, .timeout_seconds = 5}, error);
    REQUIRE(closed != nullptr);
    REQUIRE(closed->send_text("close me", error));
    std::string message;
    CHECK_FALSE(closed->receive(message, error));
    CHECK(error.find("1001") != std::string::npos);

    // timeout_seconds is for opening: a socket quiet for longer stays open.
    const auto quiet = system_http::open_websocket({.url = url, .timeout_seconds = 2}, error);
    REQUIRE_MESSAGE(quiet != nullptr, error);
    std::thread later([&] {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        std::string unsent;
        CHECK_MESSAGE(quiet->send_text("still here", unsent), unsent);
    });
    const bool heard = quiet->receive(message, error);
    later.join();
    CHECK_MESSAGE(heard, error);
    CHECK(message == "still here");
}
