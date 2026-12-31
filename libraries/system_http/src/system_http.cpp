// HTTP and HTTPS POST requests on Windows (ADRs 0043 and 0119), and WebSockets (ADR 0133), with
// WinHTTP, which comes with the system. Elsewhere this file has only the answer for systems without
// a client here.

#include "system_http/system_http.h"

#include <format>
#include <string>

#if defined(_WIN32)

#include <atomic>
#include <memory>
#include <utility>

#include <windows.h>
#include <winhttp.h>

namespace system_http {
namespace {

std::wstring widen(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

class Handle {
public:
    explicit Handle(HINTERNET handle) : m_handle(handle) {}
    ~Handle() {
        if (m_handle != nullptr) {
            WinHttpCloseHandle(m_handle);
        }
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    [[nodiscard]] HINTERNET get() const {
        return m_handle;
    }
    HINTERNET release() {
        return std::exchange(m_handle, nullptr);
    }

private:
    HINTERNET m_handle;
};

bool last_error(std::string_view what, std::string& error) {
    error = std::format("{}: Windows error {}", what, GetLastError());
    return false;
}

// A WebSocket of WinHTTP's own, which answers pings itself. One send and one receive may wait at
// once, from two threads.
class WinHttpSocket final : public WebSocket {
public:
    WinHttpSocket(HINTERNET session, HINTERNET connection, HINTERNET socket)
        : m_session(session), m_connection(connection), m_socket(socket) {}

    ~WinHttpSocket() override {
        WinHttpSocket::close();
    }
    WinHttpSocket(const WinHttpSocket&) = delete;
    WinHttpSocket& operator=(const WinHttpSocket&) = delete;

    bool send_text(std::string_view text, std::string& error) override {
        if (m_closed) {
            error = "The WebSocket is closed";
            return false;
        }
        const DWORD sent =
            WinHttpWebSocketSend(m_socket, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                 const_cast<char*>(text.data()), static_cast<DWORD>(text.size()));
        if (sent != NO_ERROR) {
            error = std::format("Sending on the WebSocket: Windows error {}", sent);
            return false;
        }
        return true;
    }

    bool receive(std::string& message, std::string& error) override {
        message.clear();
        while (true) {
            char chunk[4096];
            DWORD read = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
            const DWORD received =
                WinHttpWebSocketReceive(m_socket, chunk, sizeof(chunk), &read, &type);
            if (received != NO_ERROR) {
                error = m_closed ? std::string("The WebSocket is closed")
                                 : std::format("The WebSocket broke: Windows error {}", received);
                return false;
            }
            if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                USHORT code = 0;
                DWORD reason_size = 0;
                char reason[128]{};
                WinHttpWebSocketQueryCloseStatus(m_socket, &code, reason, sizeof(reason),
                                                 &reason_size);
                error = reason_size > 0 ? std::format("The server closed the WebSocket ({}: {})",
                                                      code, std::string_view(reason, reason_size))
                                        : std::format("The server closed the WebSocket ({})", code);
                close();
                return false;
            }
            message.append(chunk, read);
            if (message.size() > 1024 * 1024) {
                error = "The server sent a message over 1 MB";
                close();
                return false;
            }
            if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
                type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
                return true;
            }
        }
    }

    void close() override {
        if (m_closed.exchange(true)) {
            return;
        }
        // Sends the close without waiting for the server's; closing the handle then ends a receive
        // that is waiting.
        WinHttpWebSocketShutdown(m_socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
        WinHttpCloseHandle(m_socket);
    }

private:
    Handle m_session;
    Handle m_connection;
    // Closed once, by close(), from any thread: a call that uses it after that fails.
    const HINTERNET m_socket;
    std::atomic<bool> m_closed{false};
};

} // namespace

std::unique_ptr<WebSocket> open_websocket(const SocketRequest& request, std::string& error) {
    SocketUrl parts;
    if (!parse_socket_url(request.url, parts, error)) {
        return nullptr;
    }
    const std::wstring host = widen(parts.host);
    const std::wstring target = widen(parts.target);
    Handle session(WinHttpOpen(L"DreamEngine", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (session.get() == nullptr) {
        last_error("Opening WinHTTP", error);
        return nullptr;
    }
    const int timeout = static_cast<int>(request.timeout_seconds * 1000);
    WinHttpSetTimeouts(session.get(), timeout, timeout, timeout, timeout);
    Handle connection(WinHttpConnect(session.get(), host.c_str(), parts.port, 0));
    if (connection.get() == nullptr) {
        last_error(std::format("Connecting to '{}'", shown_url(request.url)), error);
        return nullptr;
    }
    const Handle opening(WinHttpOpenRequest(connection.get(), L"GET", target.c_str(), nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            parts.secure ? WINHTTP_FLAG_SECURE : 0));
    if (opening.get() == nullptr ||
        !WinHttpSetOption(opening.get(), WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        last_error("Opening the WebSocket's request", error);
        return nullptr;
    }
    std::wstring headers;
    for (const auto& [name, value] : request.headers) {
        headers += widen(name) + L": " + widen(value) + L"\r\n";
    }
    if (!WinHttpSendRequest(opening.get(),
                            headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                            static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(opening.get(), nullptr)) {
        last_error(std::format("Opening a WebSocket to '{}'", shown_url(request.url)), error);
        return nullptr;
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(opening.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (status != 101) {
        error = std::format("'{}' refused the WebSocket with HTTP status {}",
                            shown_url(request.url), status);
        return nullptr;
    }
    HINTERNET const socket = WinHttpWebSocketCompleteUpgrade(opening.get(), 0);
    if (socket == nullptr) {
        last_error("Completing the WebSocket's opening", error);
        return nullptr;
    }
    // Once open, a receive waits for as long as the server is quiet.
    DWORD forever = 0;
    WinHttpSetOption(socket, WINHTTP_OPTION_RECEIVE_TIMEOUT, &forever, sizeof(forever));
    return std::make_unique<WinHttpSocket>(session.release(), connection.release(), socket);
}

bool post(const Request& request, Response& response, std::string& error) {
    const std::wstring url = widen(request.url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) {
        return last_error(std::format("'{}' isn't a URL", shown_url(request.url)), error);
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    const Handle session(WinHttpOpen(L"DreamEngine", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (session.get() == nullptr) {
        return last_error("Opening WinHTTP", error);
    }
    const int timeout = static_cast<int>(request.timeout_seconds * 1000);
    WinHttpSetTimeouts(session.get(), timeout, timeout, timeout, timeout);
    const Handle connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (connection.get() == nullptr) {
        return last_error(std::format("Connecting to '{}'", shown_url(request.url)), error);
    }
    const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    const Handle sent(WinHttpOpenRequest(connection.get(), L"POST", path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (sent.get() == nullptr) {
        return last_error("Opening the request", error);
    }
    std::wstring headers;
    for (const auto& [name, value] : request.headers) {
        headers += widen(name) + L": " + widen(value) + L"\r\n";
    }
    void* const body = const_cast<std::byte*>(request.body.data());
    const auto size = static_cast<DWORD>(request.body.size());
    if (!WinHttpSendRequest(sent.get(), headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                            static_cast<DWORD>(-1), body, size, size, 0) ||
        !WinHttpReceiveResponse(sent.get(), nullptr)) {
        return last_error(std::format("Sending to '{}'", shown_url(request.url)), error);
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(sent.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    response = Response{.status = static_cast<int>(status), .body = {}};
    // The answer, up to 64 KB.
    while (response.body.size() < 65536) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(sent.get(), &available) || available == 0) {
            break;
        }
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(sent.get(), chunk.data(), available, &read) || read == 0) {
            break;
        }
        response.body.append(chunk.data(), read);
    }
    return true;
}

} // namespace system_http

#elif !defined(__APPLE__) && !(defined(__linux__) && !defined(__ANDROID__))

namespace system_http {

bool post(const Request& /*request*/, Response& /*response*/, std::string& error) {
    error = "This system has no HTTP client here";
    return false;
}

std::unique_ptr<WebSocket> open_websocket(const SocketRequest& /*request*/, std::string& error) {
    error = "This system has no WebSocket client here";
    return nullptr;
}

} // namespace system_http

#endif
