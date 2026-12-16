#include "dream/runtime/app.h"
#include "dream/runtime/online_services.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using namespace dream::online_services;

namespace {

const core::Config k_config = core::Config::parse("").value();

// Keeps its device id where it is told, and finds a match by sending one request through the
// platform, answering with the request's status.
class FakeOnline final : public OnlineService {
public:
    bool available() const override {
        return true;
    }
    core::Result<void> start(const Context& context) override {
        m_context = context;
        return context.files.write(context.device_file, "device");
    }
    void sign_in() override {}
    void find_match(std::string_view mode) override {
        platform::HttpRequest request;
        request.url = "https://services.example.com/" + std::string(mode);
        const core::Result<platform::HttpResponse> answer = m_context.send(request);
        m_events.push_back(Event{.kind = answer.has_value() ? EventKind::MatchFound
                                                            : EventKind::Failed,
                                 .match = {.address = "203.0.113.5", .port = 27015}});
    }
    void cancel_match() override {}
    void offer_server(const Server& /*server*/) override {}
    void set_server_players(std::uint32_t players) override {
        m_players = players;
    }
    void poll(std::vector<Event>& events) override {
        events.insert(events.end(), m_events.begin(), m_events.end());
        m_events.clear();
    }

    std::uint32_t m_players = 0;

private:
    Context m_context;
    std::vector<Event> m_events;
};

} // namespace

TEST_CASE("Online services without a module are unavailable, and every request fails") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    REQUIRE(online.initialize(app).has_value());
    CHECK_FALSE(online.available());
    CHECK(online.service() == nullptr);
    online.find_match("duo");
    online.sign_in();
    online.cancel_match();
    online.set_server_players(2);
    CHECK(online.events().empty());
    online.update();
    REQUIRE(online.events().size() == 2);
    CHECK(online.events()[0].kind == EventKind::Failed);
    CHECK_FALSE(online.events()[0].message.empty());
    online.update();
    CHECK(online.events().empty());
}

TEST_CASE("Online services keep the device id in the file given, and send through the platform") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    REQUIRE(online.initialize(app, std::make_unique<FakeOnline>(), "second.txt").has_value());
    CHECK(online.available());
    CHECK(state.user_files.contains("second.txt"));
    online.find_match("duo");
    online.update();
    REQUIRE(online.events().size() == 1);
    CHECK(online.events()[0].kind == EventKind::MatchFound);
    REQUIRE(state.http_urls.size() == 1);
    CHECK(state.http_urls[0] == "https://services.example.com/duo");

    state.http_offline = true;
    online.find_match("duo");
    online.update();
    REQUIRE(online.events().size() == 1);
    CHECK(online.events()[0].kind == EventKind::Failed);
}

TEST_CASE("Online services refuse to start without a service") {
    FakeState state;
    App app{std::make_unique<FakePlatform>(state), k_config};
    OnlineServices online;
    CHECK_FALSE(online.initialize(app, std::unique_ptr<OnlineService>{}).has_value());
}
