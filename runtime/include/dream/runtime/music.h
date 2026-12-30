#pragma once

#include "dream/audio/audio.h"
#include "dream/core/result.h"
#include "dream/music/music.h"
#include "dream/runtime/asset_manager.h"
#include "dream/runtime/audio.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dream::runtime {

class App;

// A score's text, which the project's music module reads.
struct MusicAsset {
    std::string text;
};

// Plays music that changes with the game, with the project's music module (ADR 0182): a piece is
// made of layers that come in and out by values such as how tense it is, and gives way to another
// on a bar. Typical use:
//
//     on_start:   audio.initialize(app); music.initialize(app, audio);
//                 music.play("assets:/music/house.music.toml", "calm");
//     on_update:  music.set("tension", hunted ? 1.0f : 0.0f);
//                 music.update(seconds);
//                 audio.update(world.get(), seconds);
//
// It plays on the music bus. An audio module without `timing` starts and stops layers at once, so
// they are a little apart, and doesn't fade them.
class Music {
public:
    Music();
    ~Music();
    Music(const Music&) = delete;
    Music& operator=(const Music&) = delete;

    // Creates the configured music module. Fails if the project lists none. `audio` must outlive
    // this.
    [[nodiscard]] core::Result<void> initialize(App& app, Audio& audio);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app, Audio& audio,
                                                std::unique_ptr<music::Music> module);

    // Reads a score and its sounds, such as behind a loading screen. play does it otherwise.
    [[nodiscard]] core::Result<void> load(std::string_view score);

    // Has a piece play from when the one before lets it, or its first by name for none. Call it
    // as often as you like. False, and logged once, if it can't.
    bool play(std::string_view score, std::string_view piece = {});
    void stop(float fade_seconds = 1.0f);

    // One of the scores' [values].
    void set(std::string_view value, float to);

    // Call once a frame.
    void update(float seconds);

    // The piece that plays, and one that waits, for a developer to read.
    [[nodiscard]] std::string describe() const;

private:
    struct Loaded;
    class Layers;

    core::Result<Loaded*> loaded(std::string_view score);
    core::Result<void> read(Loaded& score);

    App* m_app = nullptr;
    Audio* m_audio = nullptr;
    std::unique_ptr<music::Music> m_module;
    std::unique_ptr<Layers> m_layers;
    std::map<std::string, std::unique_ptr<Loaded>, std::less<>> m_scores;
    // What was asked for last, for when its file changes.
    std::string m_score;
    std::string m_piece;
    double m_clock = 0.0;
};

} // namespace dream::runtime
