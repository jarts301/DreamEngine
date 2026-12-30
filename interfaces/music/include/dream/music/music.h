#pragma once

#include "dream/core/handle.h"
#include "dream/core/result.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace dream::music {

// Decides which parts of the music play, how loud, and when one piece gives way to another
// (ADR 0182), by values that the game sets, such as how tense it is. It only decides:
// runtime::Music plays them. How a score is described is the module's own.

struct ScoreTag;
// What a file describes: pieces, each of layers that play at once.
using ScoreHandle = core::Handle<ScoreTag>;

struct Layer {
    // Unlike that of any other layer of any score.
    std::uint32_t id = 0;
    std::string piece;
    std::string name;
    // The asset it plays.
    std::string sound;
};

// Who plays the layers. `when` is in the seconds that Music::update counts by.
class Player {
public:
    virtual ~Player() = default;

    // Those started with the same `when` are to start on the same sample. One that already plays
    // is started once more, and goes on until it stops as it was told to.
    virtual void start(const Layer& layer, double when, bool looping, float level) = 0;
    // The one started last with this id.
    virtual void fade(std::uint32_t layer, float level, float seconds) = 0;
    // Silent by `when`, having faded for the seconds before.
    virtual void stop(std::uint32_t layer, double when, float fade_seconds) = 0;
};

// One player of music. Not thread-safe.
class Music {
public:
    static constexpr std::string_view k_module_interface = "music";

    virtual ~Music() = default;

    // Fails for a mistake in the file, and says where.
    [[nodiscard]] virtual core::Result<ScoreHandle> create_score(std::string_view text) = 0;
    // Valid until the score is destroyed.
    [[nodiscard]] virtual std::span<const Layer> layers(ScoreHandle score) const = 0;
    // One of its pieces that plays goes on until update, which stops it.
    virtual void destroy_score(ScoreHandle score) = 0;

    // Has a piece play from when the one before lets it, or its first by name for none. The one
    // that already plays goes on. False if there is none of that name.
    [[nodiscard]] virtual bool play(ScoreHandle score, std::string_view piece) = 0;
    virtual void stop(float fade_seconds) = 0;

    // For every score, also those made later. False while no score has it.
    virtual bool set(std::string_view value, float to) = 0;

    // `now` is the time of the output, in seconds.
    virtual void update(double now, Player& player) = 0;

    // The piece that plays, and one that waits for its turn, for a developer to read.
    [[nodiscard]] virtual std::string describe() const = 0;
};

} // namespace dream::music
