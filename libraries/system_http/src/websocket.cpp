// WebSockets (RFC 6455, ADR 0133) framed by the library itself, over a connection a system's own
// client opens: the system's libcurl on Linux, and Java's sockets on Android. Windows, Macs and
// iPhones have WebSockets of their own, in system_http.cpp and system_http_apple.mm.

#include "system_http/system_http.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstring>
#include <format>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace system_http {
namespace {

constexpr std::size_t k_largest_message = 1024 * 1024;
constexpr std::size_t k_largest_answer = 16 * 1024;
// Nakama pings every 15 seconds; a server silent for this long is gone.
constexpr std::uint32_t k_silence_seconds = 60;

// SHA-1, only for the opening answer's Sec-WebSocket-Accept, as RFC 6455 has it: not for security.
std::array<std::uint8_t, 20> sha1(std::string_view text) {
    std::uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::vector<std::uint8_t> data(text.begin(), text.end());
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    data.push_back(0x80);
    while (data.size() % 64 != 56) {
        data.push_back(0);
    }
    for (int i = 7; i >= 0; --i) {
        data.push_back(static_cast<std::uint8_t>(bits >> (i * 8)));
    }
    const auto rotate = [](std::uint32_t value, int by) {
        return (value << by) | (value >> (32 - by));
    };
    for (std::size_t block = 0; block < data.size(); block += 64) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const std::uint8_t* at = &data[block + static_cast<std::size_t>(i) * 4];
            w[i] = (std::uint32_t{at[0]} << 24) | (std::uint32_t{at[1]} << 16) |
                   (std::uint32_t{at[2]} << 8) | std::uint32_t{at[3]};
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rotate(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDC;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }
            const std::uint32_t next = rotate(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotate(b, 30);
            b = a;
            a = next;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::array<std::uint8_t, 20> digest{};
    for (int i = 0; i < 20; ++i) {
        digest[static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(h[i / 4] >> (24 - (i % 4) * 8));
    }
    return digest;
}

std::string base64(std::span<const std::uint8_t> bytes) {
    static constexpr std::string_view k_letters =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t group = (std::uint32_t{bytes[i]} << 16) |
                                    (i + 1 < bytes.size() ? std::uint32_t{bytes[i + 1]} << 8 : 0) |
                                    (i + 2 < bytes.size() ? std::uint32_t{bytes[i + 2]} : 0);
        text += k_letters[(group >> 18) & 63];
        text += k_letters[(group >> 12) & 63];
        text += i + 1 < bytes.size() ? k_letters[(group >> 6) & 63] : '=';
        text += i + 2 < bytes.size() ? k_letters[group & 63] : '=';
    }
    return text;
}

bool same_letters(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) ==
                      std::tolower(static_cast<unsigned char>(y));
           });
}

std::string_view trimmed(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

enum class Opcode : std::uint8_t {
    Continuation = 0x0,
    Text = 0x1,
    Binary = 0x2,
    Close = 0x8,
    Ping = 0x9,
    Pong = 0xA,
};

class FramedSocket final : public WebSocket {
public:
    FramedSocket(std::unique_ptr<Stream> stream, std::vector<std::byte> unread)
        : m_stream(std::move(stream)), m_unread(std::move(unread)),
          m_random(std::random_device{}()) {}

    ~FramedSocket() override {
        FramedSocket::close();
    }

    bool send_text(std::string_view text, std::string& error) override {
        if (!send_frame(Opcode::Text, std::as_bytes(std::span(text.data(), text.size())))) {
            error = "The WebSocket is closed";
            return false;
        }
        return true;
    }

    bool receive(std::string& message, std::string& error) override {
        message.clear();
        bool in_message = false;
        while (true) {
            std::uint8_t head[2];
            if (!take(std::as_writable_bytes(std::span(head)), error)) {
                return false;
            }
            const bool final = (head[0] & 0x80) != 0;
            const auto opcode = static_cast<Opcode>(head[0] & 0x0F);
            if ((head[0] & 0x70) != 0 || (head[1] & 0x80) != 0) {
                return fail("The server sent a frame a client can't take", error);
            }
            std::uint64_t size = head[1] & 0x7F;
            if (size >= 126) {
                std::uint8_t longer[8];
                const std::size_t count = size == 126 ? 2 : 8;
                if (!take(std::as_writable_bytes(std::span(longer, count)), error)) {
                    return false;
                }
                size = 0;
                for (std::size_t i = 0; i < count; ++i) {
                    size = (size << 8) | longer[i];
                }
            }
            const bool control = (static_cast<std::uint8_t>(opcode) & 0x08) != 0;
            if (control && (size > 125 || !final)) {
                return fail("The server sent a control frame too long or in parts", error);
            }
            if (size > k_largest_message || message.size() + size > k_largest_message) {
                return fail("The server sent a message over 1 MB", error);
            }
            std::string payload(static_cast<std::size_t>(size), '\0');
            if (!take(std::as_writable_bytes(std::span(payload.data(), payload.size())), error)) {
                return false;
            }
            switch (opcode) {
            case Opcode::Ping:
                (void)send_frame(Opcode::Pong,
                                 std::as_bytes(std::span(payload.data(), payload.size())));
                continue;
            case Opcode::Pong:
                continue;
            case Opcode::Close: {
                int code = 1005;
                if (payload.size() >= 2) {
                    code = (static_cast<unsigned char>(payload[0]) << 8) |
                           static_cast<unsigned char>(payload[1]);
                }
                const std::string reason = payload.size() > 2 ? payload.substr(2) : std::string{};
                error = reason.empty()
                            ? std::format("The server closed the WebSocket ({})", code)
                            : std::format("The server closed the WebSocket ({}: {})", code, reason);
                close();
                return false;
            }
            case Opcode::Text:
            case Opcode::Binary:
                if (in_message) {
                    return fail("The server began a message inside another", error);
                }
                in_message = true;
                break;
            case Opcode::Continuation:
                if (!in_message) {
                    return fail("The server continued a message it hadn't begun", error);
                }
                break;
            default:
                return fail("The server sent a frame of an unknown kind", error);
            }
            message += payload;
            if (final) {
                return true;
            }
        }
    }

    void close() override {
        if (m_closed.exchange(true)) {
            return;
        }
        // 1000, a normal closure. The server's answer isn't waited for.
        const std::byte code[2] = {std::byte{0x03}, std::byte{0xE8}};
        (void)write_frame(Opcode::Close, code);
        m_stream->close();
    }

private:
    bool fail(std::string_view why, std::string& error) {
        error = std::string(why);
        close();
        return false;
    }

    // Fills `bytes` from what is unread, then from the connection.
    bool take(std::span<std::byte> bytes, std::string& error) {
        std::size_t filled = 0;
        while (filled < bytes.size()) {
            if (m_unread_at < m_unread.size()) {
                const std::size_t count =
                    std::min(bytes.size() - filled, m_unread.size() - m_unread_at);
                std::memcpy(bytes.data() + filled, m_unread.data() + m_unread_at, count);
                m_unread_at += count;
                filled += count;
                continue;
            }
            if (m_closed) {
                error = "The WebSocket is closed";
                return false;
            }
            const std::size_t read = m_stream->read(bytes.subspan(filled), k_silence_seconds);
            if (read == 0) {
                error = m_closed ? "The WebSocket is closed"
                                 : "The connection broke, or the server was silent too long";
                close();
                return false;
            }
            filled += read;
        }
        return true;
    }

    bool send_frame(Opcode opcode, std::span<const std::byte> payload) {
        return !m_closed && write_frame(opcode, payload);
    }

    // A client's frames are masked, with a new key each.
    bool write_frame(Opcode opcode, std::span<const std::byte> payload) {
        const std::lock_guard lock(m_writing);
        std::vector<std::byte> frame;
        frame.reserve(payload.size() + 14);
        frame.push_back(
            std::byte{static_cast<std::uint8_t>(0x80 | static_cast<std::uint8_t>(opcode))});
        if (payload.size() < 126) {
            frame.push_back(std::byte{static_cast<std::uint8_t>(0x80 | payload.size())});
        } else if (payload.size() <= 0xFFFF) {
            frame.push_back(std::byte{0x80 | 126});
            frame.push_back(std::byte{static_cast<std::uint8_t>(payload.size() >> 8)});
            frame.push_back(std::byte{static_cast<std::uint8_t>(payload.size())});
        } else {
            frame.push_back(std::byte{0x80 | 127});
            for (int i = 7; i >= 0; --i) {
                frame.push_back(std::byte{static_cast<std::uint8_t>(
                    static_cast<std::uint64_t>(payload.size()) >> (i * 8))});
            }
        }
        const auto key = static_cast<std::uint32_t>(m_random());
        std::byte mask[4];
        for (int i = 0; i < 4; ++i) {
            mask[i] = std::byte{static_cast<std::uint8_t>(key >> (i * 8))};
            frame.push_back(mask[i]);
        }
        for (std::size_t i = 0; i < payload.size(); ++i) {
            frame.push_back(payload[i] ^ mask[i % 4]);
        }
        return m_stream->write(frame);
    }

    std::unique_ptr<Stream> m_stream;
    std::vector<std::byte> m_unread;
    std::size_t m_unread_at = 0;
    std::atomic<bool> m_closed{false};
    std::mutex m_writing;
    std::mt19937 m_random;
};

} // namespace

std::string websocket_accept(std::string_view key) {
    return base64(sha1(std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
}

std::string shown_url(std::string_view url) {
    const std::size_t scheme_end = url.find("://");
    const std::size_t host_at = scheme_end == std::string_view::npos ? 0 : scheme_end + 3;
    const std::string_view scheme = url.substr(0, host_at);
    std::string_view rest = url.substr(host_at);
    rest = rest.substr(0, rest.find_first_of("?#"));
    const std::size_t user_end = rest.substr(0, rest.find('/')).rfind('@');
    if (user_end != std::string_view::npos) {
        rest.remove_prefix(user_end + 1);
    }
    return std::string(scheme) + std::string(rest);
}

bool parse_socket_url(std::string_view url, SocketUrl& parts, std::string& error) {
    parts = {};
    const std::size_t scheme_end = url.find("://");
    const std::string_view scheme =
        scheme_end == std::string_view::npos ? std::string_view{} : url.substr(0, scheme_end);
    if (same_letters(scheme, "wss") || same_letters(scheme, "https")) {
        parts.secure = true;
        parts.port = 443;
    } else if (same_letters(scheme, "ws") || same_letters(scheme, "http")) {
        parts.port = 80;
    } else {
        error = std::format("'{}' isn't a ws://, wss://, http:// or https:// URL", shown_url(url));
        return false;
    }
    std::string_view rest = url.substr(scheme_end + 3);
    const std::size_t path_at = rest.find_first_of("/?");
    std::string_view authority = rest.substr(0, path_at);
    parts.target = path_at == std::string_view::npos ? "/" : std::string(rest.substr(path_at));
    if (parts.target.front() == '?') {
        parts.target.insert(parts.target.begin(), '/');
    }
    std::string_view port;
    if (authority.starts_with('[')) {
        const std::size_t closing = authority.find(']');
        if (closing == std::string_view::npos) {
            error = std::format("'{}' has an IPv6 address without its ']'", shown_url(url));
            return false;
        }
        parts.host = std::string(authority.substr(1, closing - 1));
        authority.remove_prefix(closing + 1);
        if (authority.starts_with(':')) {
            port = authority.substr(1);
        } else if (!authority.empty()) {
            error = std::format("'{}' has something after its IPv6 address", shown_url(url));
            return false;
        }
    } else {
        const std::size_t colon = authority.find(':');
        parts.host = std::string(authority.substr(0, colon));
        if (colon != std::string_view::npos) {
            port = authority.substr(colon + 1);
        }
    }
    if (parts.host.empty()) {
        error = std::format("'{}' has no host", shown_url(url));
        return false;
    }
    if (!port.empty()) {
        int number = 0;
        const auto [end, problem] = std::from_chars(port.data(), port.data() + port.size(), number);
        if (problem != std::errc{} || end != port.data() + port.size() || number < 1 ||
            number > 65535) {
            error = std::format("'{}' has a port that isn't one", shown_url(url));
            return false;
        }
        parts.port = static_cast<std::uint16_t>(number);
    }
    return true;
}

std::unique_ptr<WebSocket> websocket_over(std::unique_ptr<Stream> stream,
                                          const SocketRequest& request, std::string& error) {
    SocketUrl url;
    if (!parse_socket_url(request.url, url, error)) {
        return nullptr;
    }
    std::array<std::uint8_t, 16> nonce{};
    std::random_device random;
    for (std::uint8_t& byte : nonce) {
        byte = static_cast<std::uint8_t>(random());
    }
    const std::string key = base64(nonce);
    const bool usual_port = url.port == (url.secure ? 443 : 80);
    const std::string host =
        url.host.find(':') != std::string::npos ? "[" + url.host + "]" : url.host;
    std::string opening = std::format(
        "GET {} HTTP/1.1\r\nHost: {}{}\r\nUpgrade: websocket\r\n"
        "Connection: Upgrade\r\nSec-WebSocket-Key: {}\r\n"
        "Sec-WebSocket-Version: 13\r\nUser-Agent: DreamEngine\r\n",
        url.target, host, usual_port ? std::string{} : std::format(":{}", url.port), key);
    for (const auto& [name, value] : request.headers) {
        opening += std::format("{}: {}\r\n", name, value);
    }
    opening += "\r\n";
    if (!stream->write(std::as_bytes(std::span(opening.data(), opening.size())))) {
        stream->close();
        error = std::format("Sending the opening request to '{}' failed", shown_url(request.url));
        return nullptr;
    }

    // The answer's head, and any frames that came with it.
    std::vector<std::byte> answer;
    std::size_t head_end = std::string_view::npos;
    while (head_end == std::string_view::npos) {
        if (answer.size() > k_largest_answer) {
            stream->close();
            error = std::format("'{}' answered with too long a head", shown_url(request.url));
            return nullptr;
        }
        std::byte chunk[1024];
        const std::size_t read =
            stream->read(chunk, std::max<std::uint32_t>(request.timeout_seconds, 1));
        if (read == 0) {
            stream->close();
            error = std::format("'{}' didn't answer the opening request", shown_url(request.url));
            return nullptr;
        }
        answer.insert(answer.end(), chunk, chunk + read);
        const std::string_view text(reinterpret_cast<const char*>(answer.data()), answer.size());
        head_end = text.find("\r\n\r\n");
    }
    const std::string head(reinterpret_cast<const char*>(answer.data()), head_end);
    std::vector<std::byte> rest(answer.begin() + static_cast<std::ptrdiff_t>(head_end + 4),
                                answer.end());

    const std::size_t line_end = head.find("\r\n");
    const std::string_view status_line = std::string_view(head).substr(0, line_end);
    const std::size_t space = status_line.find(' ');
    if (space == std::string_view::npos || status_line.substr(space + 1, 3) != "101") {
        stream->close();
        error = std::format("'{}' refused the WebSocket: {}", shown_url(request.url),
                            space == std::string_view::npos ? status_line
                                                            : status_line.substr(space + 1));
        return nullptr;
    }
    const std::string expected = websocket_accept(key);
    bool accepted = false;
    std::size_t at = line_end == std::string::npos ? head.size() : line_end + 2;
    while (at < head.size()) {
        const std::size_t end = std::min(head.find("\r\n", at), head.size());
        const std::string_view line = std::string_view(head).substr(at, end - at);
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos &&
            same_letters(trimmed(line.substr(0, colon)), "Sec-WebSocket-Accept")) {
            accepted = trimmed(line.substr(colon + 1)) == expected;
        }
        at = end + 2;
    }
    if (!accepted) {
        stream->close();
        error =
            std::format("'{}' answered the WebSocket's opening wrongly", shown_url(request.url));
        return nullptr;
    }
    return std::make_unique<FramedSocket>(std::move(stream), std::move(rest));
}

} // namespace system_http
