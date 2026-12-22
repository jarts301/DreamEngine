#pragma once

// What the fuzzers share (ADR 0142). Each fuzz/<name>_fuzzer.cpp defines LLVMFuzzerTestOneInput,
// which libFuzzer calls over and over with bytes it changes to reach new code. Nothing here checks
// results: a fuzzer finds crashes, reads outside memory, endless loops and huge allocations.

#include "dream/core/config.h"
#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/core/result.h"
#include "dream/net_transport/net_transport.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <crtdbg.h>
#endif

namespace dream::fuzz {

inline const bool k_set_up = [] {
    // The engine logs each broken file, which would slow the fuzzer and fill its output.
    core::set_console_log_enabled(false);
#if defined(_MSC_VER)
    // A failed check of the standard library's goes to the log and ends the program, instead of
    // opening a window that waits for a click.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (const int kind : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
#endif
    return true;
}();

inline std::string_view as_text(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// The backend `name` from the module that `register_module` adds, made once for the program.
template <typename Interface, typename Register>
std::unique_ptr<Interface> make_module(Register register_module, const char* name) {
    core::ModuleRegistry registry;
    const core::Config config = core::Config::parse("").value();
    if (!register_module(registry).has_value()) {
        std::abort();
    }
    auto created = registry.create<Interface>(std::vector<std::string>{name}, config);
    if (!created.has_value()) {
        std::abort();
    }
    return std::move(created.value().instance);
}

// Reads a fuzzer's bytes as numbers and messages. Past the end, numbers are 0 and messages empty.
class Input {
public:
    explicit Input(std::span<const std::byte> bytes) : m_bytes(bytes) {}
    Input(const std::uint8_t* data, std::size_t size)
        : m_bytes(std::as_bytes(std::span<const std::uint8_t>(data, size))) {}

    [[nodiscard]] bool empty() const {
        return m_bytes.empty();
    }
    std::uint8_t u8() {
        if (m_bytes.empty()) {
            return 0;
        }
        const auto value = static_cast<std::uint8_t>(m_bytes.front());
        m_bytes = m_bytes.subspan(1);
        return value;
    }
    // A length in two bytes, then as many bytes, or as many as are left.
    std::span<const std::byte> message() {
        const std::size_t high = u8();
        const std::size_t low = u8();
        const std::size_t size = std::min(high << 8U | low, m_bytes.size());
        const std::span<const std::byte> message = m_bytes.first(size);
        m_bytes = m_bytes.subspan(size);
        return message;
    }

private:
    std::span<const std::byte> m_bytes;
};

// The network under what is tested: peers come, go and send whatever the fuzzer's bytes say, as
// someone with a program of their own can. What is sent to them goes nowhere.
class HostileTransport final : public net_transport::TransportBackend {
public:
    explicit HostileTransport(std::vector<net_transport::Event>& inbox) : m_inbox(inbox) {}

    [[nodiscard]] bool available() const override {
        return true;
    }
    [[nodiscard]] core::Result<void> host(const net_transport::HostDesc& /*desc*/) override {
        return {};
    }
    [[nodiscard]] core::Result<net_transport::PeerId>
    connect(const net_transport::ConnectDesc& /*desc*/) override {
        // Low numbers, as peers() picks, so the bytes can answer as any host connected to.
        return static_cast<net_transport::PeerId>(1 + m_connected++ % 4);
    }
    [[nodiscard]] core::Result<void> search(const net_transport::SearchDesc& /*desc*/) override {
        return {};
    }
    [[nodiscard]] core::Result<void> send(net_transport::PeerId /*peer*/, std::uint8_t /*channel*/,
                                          net_transport::Delivery /*delivery*/,
                                          std::span<const std::byte> /*data*/) override {
        return {};
    }
    void disconnect(net_transport::PeerId peer) override {
        m_inbox.push_back({.kind = net_transport::Event::Kind::Disconnected, .peer = peer});
    }
    void poll(std::vector<net_transport::Event>& events) override {
        events.insert(events.end(), m_inbox.begin(), m_inbox.end());
        m_inbox.clear();
    }
    [[nodiscard]] net_transport::PeerStats stats(net_transport::PeerId /*peer*/) const override {
        return {.round_trip_ms = 1.0};
    }
    [[nodiscard]] std::uint16_t port() const override {
        return 1;
    }
    [[nodiscard]] core::Result<void> punch(const std::string& /*address*/,
                                           std::uint16_t /*port*/) override {
        return {};
    }
    void close() override {
        m_inbox.clear();
    }

private:
    std::vector<net_transport::Event>& m_inbox;
    std::uint32_t m_connected = 0;
};

// The next thing one of four peers does.
inline net_transport::Event next_event(Input& input) {
    using Kind = net_transport::Event::Kind;
    const std::uint8_t what = input.u8();
    net_transport::Event event{.peer = static_cast<net_transport::PeerId>(1 + (what & 3U)),
                               .channel = static_cast<std::uint8_t>((what >> 2U) & 3U),
                               .delivery = (what & 0x10U) != 0 ? net_transport::Delivery::Unreliable
                                                               : net_transport::Delivery::Reliable};
    switch (what >> 5U) {
    case 0:
        event.kind = Kind::Connected;
        event.address = "192.0.2.1";
        event.port = 1000;
        event.token = input.u8();
        break;
    case 1:
        event.kind = Kind::Disconnected;
        break;
    default: {
        const std::span<const std::byte> message = input.message();
        event.kind = Kind::Received;
        event.data.assign(message.begin(), message.end());
        break;
    }
    }
    return event;
}

} // namespace dream::fuzz

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);
