// HTTPS POST requests for Platform::post_http on Linux (ADR 0109), with the libcurl the system
// has. It is loaded when the first request is sent, rather than linked, so that games build without
// it and still run where it is missing, only without sending anything. SteamOS and the desktop
// distributions have it, as libcurl.so.4.

#include "http_post.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>

namespace dream::modules::sdl3 {
namespace {

core::Error http_error(std::string message) {
    return core::Error{core::ErrorCode::IoError, std::move(message)};
}

// The parts of libcurl's API that are used, declared here because its headers aren't installed with
// it. The numbers are libcurl's and never change, which is what keeps its ABI stable.
using Curl = void;
struct CurlList;
using CurlCode = int;
using WriteFunction = std::size_t (*)(char*, std::size_t, std::size_t, void*);

constexpr long k_global_default = 3; // CURL_GLOBAL_DEFAULT
constexpr int k_url = 10002;         // CURLOPT_URL
constexpr int k_write_data = 10001;  // CURLOPT_WRITEDATA
constexpr int k_user_agent = 10018;  // CURLOPT_USERAGENT
constexpr int k_headers = 10023;     // CURLOPT_HTTPHEADER
constexpr int k_post_fields = 10015; // CURLOPT_POSTFIELDS
constexpr int k_post_size = 30120;   // CURLOPT_POSTFIELDSIZE_LARGE
constexpr int k_write_function = 20011;  // CURLOPT_WRITEFUNCTION
constexpr int k_no_signal = 99;          // CURLOPT_NOSIGNAL
constexpr int k_connect_timeout = 78;    // CURLOPT_CONNECTTIMEOUT, seconds
constexpr int k_low_speed_limit = 19;    // CURLOPT_LOW_SPEED_LIMIT, bytes a second
constexpr int k_low_speed_time = 20;     // CURLOPT_LOW_SPEED_TIME, seconds
constexpr int k_protocols = 181;         // CURLOPT_PROTOCOLS
constexpr int k_redirect_protocols = 182; // CURLOPT_REDIR_PROTOCOLS
constexpr long k_http_and_https = 1 | 2; // CURLPROTO_HTTP | CURLPROTO_HTTPS
constexpr int k_response_code = 0x200000 + 2; // CURLINFO_RESPONSE_CODE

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
            !find(library, "curl_slist_free_all", api.list_free)) {
            api.missing = "The libcurl found lacks functions it should have";
            return;
        }
        if (api.global_init(k_global_default) != 0) {
            api.missing = "libcurl couldn't start";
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

} // namespace

core::Result<platform::HttpResponse> post_http(const platform::HttpRequest& request) {
    const CurlApi& api = curl();
    if (!api.missing.empty()) {
        return http_error(api.missing);
    }
    Curl* const handle = api.init();
    if (handle == nullptr) {
        return http_error("libcurl couldn't start a request");
    }
    CurlList* headers = nullptr;
    // No Accept header unless the request has one: libcurl's "*/*" says nothing.
    headers = api.list_append(headers, "Accept:");
    for (const auto& [name, value] : request.headers) {
        headers = api.list_append(headers, std::format("{}: {}", name, value).c_str());
    }

    platform::HttpResponse response;
    const long timeout = static_cast<long>(std::max<std::uint32_t>(request.timeout_seconds, 1));
    api.setopt(handle, k_url, request.url.c_str());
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
        return http_error(std::format("Sending to '{}': {}", request.url, api.strerror(sent)));
    }
    response.status = static_cast<int>(status);
    return response;
}

} // namespace dream::modules::sdl3
