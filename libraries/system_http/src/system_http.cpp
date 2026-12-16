// HTTP and HTTPS POST requests on Windows (ADRs 0043 and 0119), with WinHTTP, which comes with the
// system. Elsewhere this file has only the answer for systems without a client here.

#include "system_http/system_http.h"

#include <format>
#include <string>

#if defined(_WIN32)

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

private:
    HINTERNET m_handle;
};

bool last_error(std::string_view what, std::string& error) {
    error = std::format("{}: Windows error {}", what, GetLastError());
    return false;
}

} // namespace

bool post(const Request& request, Response& response, std::string& error) {
    const std::wstring url = widen(request.url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) {
        return last_error(std::format("'{}' isn't a URL", request.url), error);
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
        return last_error(std::format("Connecting to '{}'", request.url), error);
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
        return last_error(std::format("Sending to '{}'", request.url), error);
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

} // namespace system_http

#endif
