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
