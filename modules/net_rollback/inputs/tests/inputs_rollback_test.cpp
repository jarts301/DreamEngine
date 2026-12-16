#include "dream/core/config.h"
#include "dream/core/module_registry.h"
#include "dream/net_rollback/net_rollback.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace dream::modules {
[[nodiscard]] core::Result<void> register_net_rollback_inputs(core::ModuleRegistry& registry);
}

using namespace dream;
using namespace dream::net_rollback;

namespace {

std::unique_ptr<RollbackBackend> make() {
    static core::ModuleRegistry registry;
    static const bool registered = modules::register_net_rollback_inputs(registry).has_value();
    REQUIRE(registered);
    const core::Config config = core::Config::parse("").value();
    auto created = registry.create<RollbackBackend>(std::vector<std::string>{"inputs"}, config);
    REQUIRE(created.has_value());
    return std::move(created.value().instance);
}

std::vector<std::byte> input(int value) {
    return {static_cast<std::byte>(value)};
}

int value_of(const std::vector<std::byte>& bytes) {
    return bytes.empty() ? -1 : static_cast<int>(bytes[0]);
}

// A game whose state is a sum: each frame adds both players' inputs, with the frame's number, so
// any input in the wrong frame changes it.
struct Sum {
    std::uint64_t total = 0;
    std::vector<std::uint64_t> saved = std::vector<std::uint64_t>(4096, 0);
    int loads = 0;
    int replays = 0;

    void run(RollbackBackend& backend, const std::vector<Request>& requests) {
        for (const Request& request : requests) {
            if (request.kind == Request::Kind::Load) {
                total = saved[request.frame];
                ++loads;
                continue;
            }
            for (const std::vector<std::byte>& bytes : request.inputs) {
                total = total * 31 + static_cast<std::uint64_t>(value_of(bytes) + 2) *
                                         (request.frame + 1);
            }
            replays += request.replaying ? 1 : 0;
            saved[request.frame + 1] = total;
            backend.saved(request.frame + 1, total);
        }
    }
};

void send(RollbackBackend& from, std::uint8_t from_player, RollbackBackend& to,
          std::uint8_t to_player) {
    std::vector<std::byte> message;
    from.write(to_player, message);
    REQUIRE_FALSE(message.empty());
    to.read(from_player, message);
}

SessionDesc session(std::uint8_t local, std::uint32_t delay = 2, std::uint32_t prediction = 8) {
    return SessionDesc{.players = 2,
                       .local = local,
                       .input_delay = delay,
                       .max_prediction = prediction,
                       .checksum_interval = 5};
}

} // namespace

TEST_CASE("Inputs rollback plays each frame with every player's input, delayed") {
    auto a = make();
    auto b = make();
    a->start(session(0));
    b->start(session(1));
    Sum sa;
    Sum sb;
    a->saved(0, 0);
    b->saved(0, 0);
    for (int frame = 0; frame < 40; ++frame) {
        std::vector<Request> requests;
        a->advance(input(frame % 3), requests);
        sa.run(*a, requests);
        requests.clear();
        b->advance(input(frame % 5), requests);
        sb.run(*b, requests);
        send(*a, 0, *b, 1);
        send(*b, 1, *a, 0);
    }
    CHECK(a->frame() == 40);
    CHECK(b->frame() == 40);
    // Each frame's inputs come before the next frame: nothing is ever guessed wrong.
    CHECK(a->stats().rollbacks == 0);
    CHECK(sa.total == sb.total);
    CHECK(a->stats().checksums_compared > 0);
    CHECK(a->stats().desyncs == 0);
    CHECK(a->confirmed_checksum(35) == b->confirmed_checksum(35));
}

TEST_CASE("Inputs rollback goes back when a late input differs from its guess") {
    auto a = make();
    auto b = make();
    a->start(session(0, 0));
    b->start(session(1, 0));
    Sum sa;
    Sum sb;
    a->saved(0, 0);
    b->saved(0, 0);

    // Five frames each without hearing from the other: B's inputs change, so A's guesses are wrong.
    for (int frame = 0; frame < 5; ++frame) {
        std::vector<Request> requests;
        a->advance(input(1), requests);
        sa.run(*a, requests);
        requests.clear();
        b->advance(input(frame), requests);
        sb.run(*b, requests);
    }
    CHECK(a->stats().rollbacks == 0);
    send(*b, 1, *a, 0);
    send(*a, 0, *b, 1);

    std::vector<Request> requests;
    a->advance(input(1), requests);
    // B's first input, 0, differed from A's guess, nothing: A goes back to frame 0.
    REQUIRE(requests.size() == 7);
    CHECK(requests[0].kind == Request::Kind::Load);
    CHECK(requests[0].frame == 0);
    CHECK(requests[1].replaying);
    CHECK(value_of(requests[2].inputs[1]) == 1);
    CHECK_FALSE(requests[6].replaying);
    sa.run(*a, requests);
    requests.clear();
    b->advance(input(5), requests);
    sb.run(*b, requests);
    CHECK(a->stats().rollbacks == 1);
    CHECK(a->stats().replayed_frames == 5);
    CHECK(b->stats().rollbacks == 1);

    for (int frame = 6; frame < 30; ++frame) {
        send(*a, 0, *b, 1);
        send(*b, 1, *a, 0);
        requests.clear();
        a->advance(input(1), requests);
        sa.run(*a, requests);
        requests.clear();
        b->advance(input(frame), requests);
        sb.run(*b, requests);
    }
    send(*a, 0, *b, 1);
    send(*b, 1, *a, 0);
    REQUIRE(a->confirmed_frame().has_value());
    const std::uint32_t frame = *a->confirmed_frame();
    CHECK(a->confirmed_checksum(frame) == b->confirmed_checksum(frame));
    CHECK(a->stats().desyncs == 0);
    CHECK(b->stats().desyncs == 0);
}

TEST_CASE("Inputs rollback waits rather than guess too far ahead") {
    auto a = make();
    a->start(session(0, 0, 3));
    Sum sa;
    a->saved(0, 0);
    for (int frame = 0; frame < 3; ++frame) {
        CHECK(a->can_advance());
        std::vector<Request> requests;
        a->advance(input(0), requests);
        sa.run(*a, requests);
    }
    CHECK_FALSE(a->can_advance());
    std::vector<Request> requests;
    a->advance(input(0), requests);
    CHECK(requests.empty());
    CHECK(a->stats().waits == 1);
    CHECK(a->frame() == 3);
}

TEST_CASE("Inputs rollback finds checksums that differ") {
    auto a = make();
    auto b = make();
    a->start(session(0));
    b->start(session(1));
    Sum sa;
    Sum sb;
    a->saved(0, 0);
    b->saved(0, 0);
    for (int frame = 0; frame < 30; ++frame) {
        std::vector<Request> requests;
        a->advance(input(0), requests);
        sa.run(*a, requests);
        requests.clear();
        b->advance(input(0), requests);
        sb.run(*b, requests);
        if (frame == 12) {
            // B's game isn't deterministic: its state drifts.
            sb.total += 1;
        }
        send(*a, 0, *b, 1);
        send(*b, 1, *a, 0);
    }
    CHECK(a->stats().desyncs > 0);
    CHECK(b->stats().desyncs > 0);
    REQUIRE(a->stats().first_desync.has_value());
    CHECK(*a->stats().first_desync == 15);
}

TEST_CASE("Inputs rollback ignores broken messages and other players' numbers") {
    auto a = make();
    a->start(session(0));
    const std::vector<std::byte> junk{std::byte{'R'}, std::byte{1}, std::byte{0xff}};
    a->read(1, junk);
    a->read(0, junk);
    a->read(7, junk);
    std::vector<std::byte> message;
    a->write(0, message);
    CHECK(message.empty());
    a->write(1, message);
    CHECK_FALSE(message.empty());
    CHECK(a->frame() == 0);
}

TEST_CASE("Inputs rollback says how far ahead it is") {
    auto a = make();
    auto b = make();
    a->start(session(0));
    b->start(session(1));
    Sum sa;
    a->saved(0, 0);
    for (int frame = 0; frame < 6; ++frame) {
        std::vector<Request> requests;
        a->advance(input(0), requests);
        sa.run(*a, requests);
    }
    // B has heard nothing from A: A is 6 frames past what B said, and B 0 past what A said.
    send(*b, 1, *a, 0);
    CHECK(a->frames_ahead(1) == doctest::Approx(3.0f));
    send(*a, 0, *b, 1);
    send(*b, 1, *a, 0);
    // Now B says A is 6 ahead of it, and A that it is 6 ahead of B.
    CHECK(a->frames_ahead(1) == doctest::Approx(6.0f));
    CHECK(a->frames_ahead(0) == 0.0f);
}

TEST_CASE("Inputs rollback keeps inputs that come before their frame is played") {
    auto a = make();
    auto b = make();
    a->start(session(0));
    b->start(session(1));
    Sum sa;
    a->saved(0, 0);
    // A starts first and plays six frames, guessing B's inputs, before B plays any.
    for (int frame = 0; frame < 6; ++frame) {
        std::vector<Request> requests;
        a->advance(input(frame + 1), requests);
        sa.run(*a, requests);
    }
    send(*a, 0, *b, 1);
    // B now knows A's inputs for frames 2 to 7, ahead of every frame it has played.
    Sum sb;
    b->saved(0, 0);
    for (std::uint32_t frame = 0; frame < 6; ++frame) {
        std::vector<Request> requests;
        b->advance(input(0), requests);
        REQUIRE(requests.size() == 1);
        const int expected = frame < 2 ? -1 : static_cast<int>(frame) - 1;
        CHECK(value_of(requests[0].inputs[0]) == expected);
        sb.run(*b, requests);
    }
    CHECK(b->stats().rollbacks == 0);
}

namespace {

void put_number(std::vector<std::byte>& bytes, std::uint64_t value) {
    while (value >= 0x80) {
        bytes.push_back(static_cast<std::byte>((value & 0x7f) | 0x80));
        value >>= 7;
    }
    bytes.push_back(static_cast<std::byte>(value));
}

// A message from player 1, as a changed program could send it: `count` inputs from `first`, and
// a checksum for `checksum_frame`.
std::vector<std::byte> forged(std::uint32_t first, std::uint32_t count,
                              std::uint32_t checksum_frame) {
    std::vector<std::byte> bytes{std::byte{'R'}, std::byte{1}};
    put_number(bytes, first + count);  // Its frame.
    put_number(bytes, 1024);           // Its lead, 0.
    put_number(bytes, 0);              // The first of ours it wants.
    put_number(bytes, first);
    put_number(bytes, count);
    for (std::uint32_t i = 0; i < count; ++i) {
        put_number(bytes, 1);
        bytes.push_back(std::byte{9});
    }
    put_number(bytes, 1);
    put_number(bytes, checksum_frame);
    for (int i = 0; i < 8; ++i) {
        bytes.push_back(std::byte{0});
    }
    return bytes;
}

} // namespace

TEST_CASE("Inputs rollback refuses inputs and checksums further ahead than a player can be") {
    auto a = make();
    a->start(session(0));
    // With 2 frames of delay and 8 of prediction, nothing past frame 2 + 2 + 8 + 8 = 20 at frame 0.
    a->read(1, forged(5, 16, 20));
    CHECK(a->stats().refused == 0);
    a->read(1, forged(1'000'000, 128, 4'000'000'000u));
    CHECK(a->stats().refused == 129);
    a->read(1, forged(15, 10, 30));
    CHECK(a->stats().refused == 129 + 4 + 1);
}

namespace {

// A message changed as a bad network or a changed program could: bits flipped, cut short, bytes
// put in or added, or none of it the message's own. The same seed gives the same messages.
std::vector<std::byte> mutated(const std::vector<std::byte>& message, std::mt19937& random) {
    std::vector<std::byte> bytes = message;
    const auto any = [&random](std::size_t below) {
        return below == 0 ? std::size_t{0} : std::uniform_int_distribution<std::size_t>(0, below - 1)(random);
    };
    switch (any(5)) {
    case 0:
        for (std::size_t i = 0, flips = 1 + any(4); i < flips && !bytes.empty(); ++i) {
            bytes[any(bytes.size())] ^= static_cast<std::byte>(1u << any(8));
        }
        break;
    case 1:
        bytes.resize(any(bytes.size() + 1));
        break;
    case 2:
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(any(bytes.size() + 1)),
                     static_cast<std::byte>(any(256)));
        break;
    case 3:
        for (std::size_t i = 0, more = 1 + any(64); i < more; ++i) {
            bytes.push_back(static_cast<std::byte>(any(256)));
        }
        break;
    default:
        bytes.resize(any(256));
        for (std::byte& value : bytes) {
            value = static_cast<std::byte>(any(256));
        }
        break;
    }
    return bytes;
}

} // namespace

TEST_CASE("Inputs rollback survives broken and hostile messages") {
    auto a = make();
    auto b = make();
    a->start(session(0));
    b->start(session(1));
    Sum sa;
    Sum sb;
    a->saved(0, 0);
    b->saved(0, 0);
    for (int frame = 0; frame < 30; ++frame) {
        std::vector<Request> requests;
        a->advance(input(frame % 3), requests);
        sa.run(*a, requests);
        requests.clear();
        b->advance(input(frame % 5), requests);
        sb.run(*b, requests);
        send(*a, 0, *b, 1);
        send(*b, 1, *a, 0);
    }
    std::vector<std::byte> valid;
    b->write(0, valid);
    REQUIRE_FALSE(valid.empty());

    const std::uint32_t frame = a->frame();
    std::mt19937 random(121);
    for (int i = 0; i < 20'000; ++i) {
        a->read(1, mutated(valid, random));
    }
    // Still at its frame, and still able to play on.
    CHECK(a->frame() == frame);
    std::vector<Request> requests;
    a->advance(input(1), requests);
    CHECK_FALSE(requests.empty());
}
