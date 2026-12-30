// HTTP and HTTPS POST requests on Linux (ADRs 0109 and 0119), with the libcurl the system has, and
// WebSockets (ADR 0133), framed by websocket.cpp over a connection libcurl opens, since the
// distributions' libcurl is mostly built without its own. It is loaded when the first request is
// sent, rather than linked, so that games build without it and still run where it is missing, only
// without sending anything. SteamOS and the desktop distributions have it, as libcurl.so.4.

#include "system_http/system_http.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <dlfcn.h>
#include <poll.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <string>

namespace system_http {
namespace {

// The parts of libcurl's API that are used, declared here because its headers aren't installed with
// it. The numbers are libcurl's and never change, which is what keeps its ABI stable.
using Curl = void;
struct CurlList;
using CurlCode = int;
using WriteFunction = std::size_t (*)(char*, std::size_t, std::size_t, void*);

constexpr long k_global_default = 3;           // CURL_GLOBAL_DEFAULT
constexpr int k_url = 10002;                   // CURLOPT_URL
constexpr int k_write_data = 10001;            // CURLOPT_WRITEDATA
constexpr int k_user_agent = 10018;            // CURLOPT_USERAGENT
constexpr int k_headers = 10023;               // CURLOPT_HTTPHEADER
constexpr int k_post_fields = 10015;           // CURLOPT_POSTFIELDS
constexpr int k_post_size = 30120;             // CURLOPT_POSTFIELDSIZE_LARGE
constexpr int k_write_function = 20011;        // CURLOPT_WRITEFUNCTION
constexpr int k_no_signal = 99;                // CURLOPT_NOSIGNAL
constexpr int k_connect_timeout = 78;          // CURLOPT_CONNECTTIMEOUT, seconds
constexpr int k_low_speed_limit = 19;          // CURLOPT_LOW_SPEED_LIMIT, bytes a second
constexpr int k_low_speed_time = 20;           // CURLOPT_LOW_SPEED_TIME, seconds
constexpr int k_protocols = 181;               // CURLOPT_PROTOCOLS
constexpr int k_redirect_protocols = 182;      // CURLOPT_REDIR_PROTOCOLS
constexpr long k_http_and_https = 1 | 2;       // CURLPROTO_HTTP | CURLPROTO_HTTPS
constexpr int k_response_code = 0x200000 + 2;  // CURLINFO_RESPONSE_CODE
constexpr int k_connect_only = 141;            // CURLOPT_CONNECT_ONLY
constexpr int k_active_socket = 0x500000 + 44; // CURLINFO_ACTIVESOCKET
constexpr CurlCode k_again = 81;               // CURLE_AGAIN

struct CurlApi {
    CurlCode (*global_init)(long) = nullptr;
    Curl* (*init)() = nullptr;
    void (*cleanup)(Curl*) = nullptr;
    CurlCode (*setopt)(Curl*, int, ...) = nullptr;
    CurlCode (*perform)(Curl*) = nullptr;
    CurlCode (*getinfo)(Curl*, int, ...) = nullptr;
    const char* (*strerror)(CurlCode) = nullptr;
    CurlList* (*list_append)(CurlList*, const char*) = nullptr;
    void (*list_free)(CurlList*) = nullptr;
    CurlCode (*send)(Curl*, const void*, std::size_t, std::size_t*) = nullptr;
    CurlCode (*recv)(Curl*, void*, std::size_t, std::size_t*) = nullptr;
    std::string missing;
};

template <typename Function>
bool find(void* library, const char* name, Function& function) {
    function = reinterpret_cast<Function>(dlsym(library, name));
    return function != nullptr;
}

// Loaded once, and kept until the program ends. curl_global_init isn't safe to call while other
// threads might, so it runs here, under the once.
const CurlApi& curl() {
    static CurlApi api;
    static std::once_flag loaded;
    std::call_once(loaded, [] {
        void* library = nullptr;
        for (const char* name : {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"}) {
            library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (library != nullptr) {
                break;
            }
        }
        if (library == nullptr) {
            api.missing = "libcurl isn't installed: install libcurl4 to send HTTP requests";
            return;
        }
        if (!find(library, "curl_global_init", api.global_init) ||
            !find(library, "curl_easy_init", api.init) ||
            !find(library, "curl_easy_cleanup", api.cleanup) ||
            !find(library, "curl_easy_setopt", api.setopt) ||
            !find(library, "curl_easy_perform", api.perform) ||
            !find(library, "curl_easy_getinfo", api.getinfo) ||
            !find(library, "curl_easy_strerror", api.strerror) ||
            !find(library, "curl_slist_append", api.list_append) ||
            !find(library, "curl_slist_free_all", api.list_free) ||
            !find(library, "curl_easy_send", api.send) ||
            !find(library, "curl_easy_recv", api.recv)) {
            api.missing = "The libcurl found lacks functions it should have";
            return;
        }
        if (api.global_init(k_global_default) != 0) {
            api.missing = "libcurl couldn't start";
        }
        // Writing to a connection the server has closed raises SIGPIPE, which ends the program:
        // OpenSSL writes that way, and with CURLOPT_NOSIGNAL libcurl leaves it to the program. A
        // program that handles it itself keeps doing so.
        struct sigaction action = {};
        if (sigaction(SIGPIPE, nullptr, &action) == 0 && (action.sa_flags & SA_SIGINFO) == 0 &&
            action.sa_handler == SIG_DFL) {
            action.sa_handler = SIG_IGN;
            sigaction(SIGPIPE, &action, nullptr);
        }
    });
    return api;
}

// Gathers the answer, up to 64 KB, which is all an upload's reply needs.
std::size_t keep_answer(char* data, std::size_t size, std::size_t count, void* user_data) {
    auto* const body = static_cast<std::string*>(user_data);
    const std::size_t bytes = size * count;
    body->append(data, std::min(bytes, 65536 - std::min<std::size_t>(body->size(), 65536)));
    return bytes;
}

// A connection libcurl opened, with its TLS for wss://, which websocket.cpp frames. Its handle is
// used from a reading and a writing thread, one call at a time, without blocking inside libcurl.
class CurlStream final : public Stream {
public:
    CurlStream(Curl* handle, int socket) : m_handle(handle), m_socket(socket) {}

    ~CurlStream() override {
        curl().cleanup(m_handle);
    }

    bool write(std::span<const std::byte> bytes) override {
        std::size_t written = 0;
        while (written < bytes.size()) {
            if (m_closed) {
                return false;
            }
            std::size_t sent = 0;
            CurlCode code = 0;
            {
                const std::lock_guard lock(m_using);
                code = curl().send(m_handle, bytes.data() + written, bytes.size() - written, &sent);
            }
            if (code == k_again) {
                pollfd wait{.fd = m_socket, .events = POLLOUT, .revents = 0};
                ::poll(&wait, 1, 250);
                continue;
            }
            if (code != 0) {
                return false;
            }
            written += sent;
        }
        return true;
    }

    std::size_t read(std::span<std::byte> bytes, std::uint32_t silence_seconds) override {
        const auto give_up =
            std::chrono::steady_clock::now() + std::chrono::seconds(silence_seconds);
        while (!m_closed) {
            std::size_t received = 0;
            CurlCode code = 0;
            {
                // Asked first: TLS may hold bytes already read from the socket.
                const std::lock_guard lock(m_using);
                code = curl().recv(m_handle, bytes.data(), bytes.size(), &received);
            }
            if (code == 0) {
                return received; // 0 when the server closed the connection.
            }
            if (code != k_again || std::chrono::steady_clock::now() >= give_up) {
                return 0;
            }
            // A quarter of a second at most, so a close from another thread is soon seen.
            pollfd wait{.fd = m_socket, .events = POLLIN, .revents = 0};
            ::poll(&wait, 1, 250);
        }
        return 0;
    }

    void close() override {
        m_closed = true;
    }

private:
    Curl* m_handle;
    int m_socket;
    std::mutex m_using;
    std::atomic<bool> m_closed{false};
};

} // namespace

std::unique_ptr<WebSocket> open_websocket(const SocketRequest& request, std::string& error) {
    const CurlApi& api = curl();
    if (!api.missing.empty()) {
        error = api.missing;
        return nullptr;
    }
    SocketUrl parts;
    if (!parse_socket_url(request.url, parts, error)) {
        return nullptr;
    }
    Curl* const handle = api.init();
    if (handle == nullptr) {
        error = "libcurl couldn't start a connection";
        return nullptr;
    }
    // libcurl only connects, with TLS for wss://; the WebSocket's own request is websocket.cpp's.
    std::string url = std::string(request.url);
    url.replace(0, url.find("://"), parts.secure ? "https" : "http");
    const long timeout = static_cast<long>(std::max<std::uint32_t>(request.timeout_seconds, 1));
    api.setopt(handle, k_url, url.c_str());
    api.setopt(handle, k_protocols, k_http_and_https);
    api.setopt(handle, k_no_signal, 1L);
    api.setopt(handle, k_connect_timeout, timeout);
    api.setopt(handle, k_connect_only, 1L);
    const CurlCode connected = api.perform(handle);
    long socket = -1;
    if (connected == 0) {
        // CURLINFO_ACTIVESOCKET gives a curl_socket_t, an int on Linux.
        int active = -1;
        api.getinfo(handle, k_active_socket, &active);
        socket = active;
    }
    if (connected != 0 || socket < 0) {
        error = std::format("Connecting to '{}': {}", shown_url(request.url),
                            connected != 0 ? api.strerror(connected) : "no connection");
        api.cleanup(handle);
        return nullptr;
    }
    return websocket_over(std::make_unique<CurlStream>(handle, static_cast<int>(socket)), request,
                          error);
}

bool post(const Request& request, Response& response, std::string& error) {
    const CurlApi& api = curl();
    if (!api.missing.empty()) {
        error = api.missing;
        return false;
    }
    Curl* const handle = api.init();
    if (handle == nullptr) {
        error = "libcurl couldn't start a request";
        return false;
    }
    CurlList* headers = nullptr;
    // No Accept header unless the request has one: libcurl's "*/*" says nothing.
    headers = api.list_append(headers, "Accept:");
    for (const auto& [name, value] : request.headers) {
        headers = api.list_append(headers, std::format("{}: {}", name, value).c_str());
    }

    response = {};
    const std::string url(request.url);
    const long timeout = static_cast<long>(std::max<std::uint32_t>(request.timeout_seconds, 1));
    api.setopt(handle, k_url, url.c_str());
    api.setopt(handle, k_protocols, k_http_and_https);
    api.setopt(handle, k_redirect_protocols, k_http_and_https);
    // Signals would interrupt the game's other threads, and are only needed for timeouts while
    // looking up names without the threaded resolver that distributions build libcurl with.
    api.setopt(handle, k_no_signal, 1L);
    // As the other platforms' timeouts: for connecting, and for the server to answer, rather than
    // for the whole exchange, which a slow but working connection could take longer than.
    api.setopt(handle, k_connect_timeout, timeout);
    api.setopt(handle, k_low_speed_limit, 1L);
    api.setopt(handle, k_low_speed_time, timeout);
    api.setopt(handle, k_user_agent, "DreamEngine");
    api.setopt(handle, k_headers, headers);
    api.setopt(handle, k_post_size, static_cast<long long>(request.body.size()));
    api.setopt(handle, k_post_fields, request.body.empty() ? static_cast<const void*>("")
                                                            : request.body.data());
    api.setopt(handle, k_write_function, &keep_answer);
    api.setopt(handle, k_write_data, &response.body);

    const CurlCode sent = api.perform(handle);
    long status = 0;
    if (sent == 0) {
        api.getinfo(handle, k_response_code, &status);
    }
    api.list_free(headers);
    api.cleanup(handle);
    if (sent != 0) {
        error = std::format("Sending to '{}': {}", shown_url(request.url), api.strerror(sent));
        return false;
    }
    response.status = static_cast<int>(status);
    return true;
}

} // namespace system_http

#endif // Linux
