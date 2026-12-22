// A WebSocket's server: its answer to the opening, right or not, then its frames.
#include "fuzz.h"

#include "system_http/system_http.h"

namespace {

class ServerStream final : public system_http::Stream {
public:
    ServerStream(std::span<const std::byte> frames, bool honest) : m_honest(honest) {
        m_left.assign(frames.begin(), frames.end());
    }

    bool write(std::span<const std::byte> bytes) override {
        if (!m_honest) {
            return true;
        }
        m_opening += dream::fuzz::as_text(bytes);
        constexpr std::string_view k_key = "Sec-WebSocket-Key: ";
        const std::size_t key = m_opening.find(k_key);
        if (key == std::string::npos || m_opening.find("\r\n\r\n") == std::string::npos) {
            return true;
        }
        const std::size_t start = key + k_key.size();
        const std::string answer =
            "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " +
            system_http::websocket_accept(
                m_opening.substr(start, m_opening.find("\r\n", start) - start)) +
            "\r\n\r\n";
        const auto answered = std::as_bytes(std::span(answer.data(), answer.size()));
        m_left.insert(m_left.begin(), answered.begin(), answered.end());
        m_honest = false;
        return true;
    }
    std::size_t read(std::span<std::byte> bytes, std::uint32_t /*silence_seconds*/) override {
        const std::size_t count = std::min(bytes.size(), m_left.size() - m_at);
        std::copy_n(m_left.begin() + static_cast<std::ptrdiff_t>(m_at), count, bytes.begin());
        m_at += count;
        return count;
    }
    void close() override {
        m_at = m_left.size();
    }

private:
    bool m_honest;
    std::string m_opening;
    std::vector<std::byte> m_left;
    std::size_t m_at = 0;
};

} // namespace

int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    dream::fuzz::Input input(data, size);
    const bool honest = input.u8() % 4 != 0;
    const std::size_t used = size == 0 ? 0 : 1;
    std::string error;
    const auto socket = system_http::websocket_over(
        std::make_unique<ServerStream>(std::as_bytes(std::span(data + used, size - used)), honest),
        {.url = "ws://example.com/ws", .timeout_seconds = 1}, error);
    if (socket != nullptr) {
        std::string message;
        for (int i = 0; i < 64 && socket->receive(message, error); ++i) {
        }
    }
    system_http::SocketUrl parts;
    static_cast<void>(system_http::parse_socket_url(
        dream::fuzz::as_text(std::as_bytes(std::span(data, size))), parts, error));
    return 0;
}
