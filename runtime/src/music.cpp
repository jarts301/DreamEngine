#include "dream/runtime/music.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/app.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <utility>

namespace dream::runtime {
namespace {

core::Result<MusicAsset> load_music(AssetLoadContext& context) {
    const auto file = context.files.read(context.path);
    if (!file.has_value()) {
        return file.error();
    }
    const auto* const text = reinterpret_cast<const char*>(file.value().data());
    return MusicAsset{std::string(text, file.value().size())};
}

} // namespace

struct Music::Loaded {
    std::string path;
    AssetRef<MusicAsset> asset;
    std::uint32_t version = 0;
    music::ScoreHandle score;
    // By the layers' ids.
    std::map<std::uint32_t, AssetRef<SoundAsset>> sounds;
    bool failed = false;
};

// Plays what the module decides, through Audio.
class Music::Layers final : public music::Player {
public:
    Layers(Audio& audio, const std::map<std::string, std::unique_ptr<Loaded>, std::less<>>& scores)
        : m_audio(audio), m_scores(scores), m_timing(audio.device()->features().timing) {}

    ~Layers() override {
        for (const auto& [layer, voice] : m_voices) {
            m_audio.stop(voice);
        }
        for (const Later& later : m_later) {
            m_audio.stop(later.voice);
        }
    }

    [[nodiscard]] bool timing() const noexcept {
        return m_timing;
    }

    void start(const music::Layer& layer, double when, bool looping, float level) override {
        const audio::PlayDesc desc{
            .bus = audio::Bus::Music, .looping = looping, .start_at = when, .level = level};
        if (m_timing) {
            m_voices.insert_or_assign(layer.id, m_audio.play(sound_of(layer.id), desc));
        } else {
            m_voices.insert_or_assign(layer.id, audio::VoiceHandle{});
            m_later.push_back({.when = when, .layer = layer.id, .desc = desc});
        }
    }

    void fade(std::uint32_t layer, float level, float seconds) override {
        for (Later& later : m_later) {
            if (later.desc.has_value() && later.layer == layer) {
                later.desc->level = level;
            }
        }
        if (const auto found = m_voices.find(layer);
            found != m_voices.end() && found->second.is_valid()) {
            m_audio.device()->fade(found->second, level, seconds);
        }
    }

    void stop(std::uint32_t layer, double when, float fade_seconds) override {
        const auto found = m_voices.find(layer);
        if (found == m_voices.end()) {
            return;
        }
        const audio::VoiceHandle voice = found->second;
        m_voices.erase(found);
        std::erase_if(m_later, [&](const Later& later) {
            return later.desc.has_value() && later.layer == layer;
        });
        if (m_timing) {
            m_audio.device()->stop_at(voice, when, fade_seconds);
        } else if (voice.is_valid()) {
            // When the fade would begin, as the next piece does.
            m_later.push_back({.when = when - static_cast<double>(fade_seconds), .voice = voice});
        }
    }

    // What a device without timing leaves to this.
    void catch_up(double now) {
        for (std::size_t i = 0; i < m_later.size();) {
            const Later later = m_later[i];
            if (later.when > now) {
                ++i;
                continue;
            }
            m_later.erase(m_later.begin() + static_cast<std::ptrdiff_t>(i));
            if (!later.desc.has_value()) {
                m_audio.stop(later.voice);
                continue;
            }
            audio::PlayDesc desc = *later.desc;
            desc.start_at.reset();
            desc.volume = std::exchange(desc.level, 1.0f);
            m_voices.insert_or_assign(later.layer, m_audio.play(sound_of(later.layer), desc));
        }
    }

private:
    struct Later {
        double when = 0.0;
        std::uint32_t layer = 0;
        // To start it with, or nothing to stop `voice`.
        std::optional<audio::PlayDesc> desc;
        audio::VoiceHandle voice;
    };

    [[nodiscard]] AssetRef<SoundAsset> sound_of(std::uint32_t layer) const {
        for (const auto& [path, score] : m_scores) {
            if (const auto found = score->sounds.find(layer); found != score->sounds.end()) {
                return found->second;
            }
        }
        return nullptr;
    }

    Audio& m_audio;
    const std::map<std::string, std::unique_ptr<Loaded>, std::less<>>& m_scores;
    bool m_timing;
    // The voice started last for each layer that wasn't told to stop.
    std::unordered_map<std::uint32_t, audio::VoiceHandle> m_voices;
    std::vector<Later> m_later;
};

Music::Music() = default;
Music::~Music() = default;

core::Result<void> Music::initialize(App& app, Audio& audio) {
    core::Result<std::unique_ptr<music::Music>> module = app.create_module<music::Music>();
    if (!module.has_value()) {
        return module.error();
    }
    return initialize(app, audio, std::move(module).value());
}

core::Result<void> Music::initialize(App& app, Audio& audio, std::unique_ptr<music::Music> module) {
    if (module == nullptr || audio.device() == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Music needs a music module, and Audio to be initialized"};
    }
    m_layers.reset();
    m_scores.clear();
    m_app = &app;
    m_audio = &audio;
    m_module = std::move(module);
    m_layers = std::make_unique<Layers>(audio, m_scores);
    app.assets().register_loader<MusicAsset>(&load_music);
    return {};
}

core::Result<void> Music::read(Loaded& score) {
    score.version = score.asset.version();
    const core::Result<music::ScoreHandle> made = m_module->create_score(score.asset->text);
    if (!made.has_value()) {
        return core::Error{made.error().code,
                           std::format("'{}': {}", score.path, made.error().message)};
    }
    std::map<std::uint32_t, AssetRef<SoundAsset>> sounds;
    for (const music::Layer& layer : m_module->layers(made.value())) {
        core::Result<AssetRef<SoundAsset>> sound = m_app->assets().load<SoundAsset>(layer.sound);
        if (!sound.has_value()) {
            m_module->destroy_score(made.value());
            return core::Error{sound.error().code,
                               std::format("'{}': {}", score.path, sound.error().message)};
        }
        sounds.emplace(layer.id, std::move(sound).value());
    }
    m_module->destroy_score(score.score);
    score.score = made.value();
    score.sounds = std::move(sounds);
    return {};
}

core::Result<Music::Loaded*> Music::loaded(std::string_view score) {
    if (m_module == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Music isn't initialized"};
    }
    if (const auto found = m_scores.find(score); found != m_scores.end()) {
        return found->second.get();
    }
    auto made = std::make_unique<Loaded>();
    made->path = std::string(score);
    auto asset = m_app->assets().load<MusicAsset>(score);
    core::Result<void> done;
    if (asset.has_value()) {
        made->asset = std::move(asset).value();
        done = read(*made);
    } else {
        done = asset.error();
    }
    // Kept even so, for it not to be read again each frame.
    made->failed = !done.has_value();
    Loaded* const kept = m_scores.emplace(made->path, std::move(made)).first->second.get();
    if (!done.has_value()) {
        return done.error();
    }
    return kept;
}

core::Result<void> Music::load(std::string_view score) {
    const core::Result<Loaded*> found = loaded(score);
    if (!found.has_value()) {
        return found.error();
    }
    if (found.value()->failed) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           std::format("'{}' can't be played", score)};
    }
    return {};
}

bool Music::play(std::string_view score, std::string_view piece) {
    const core::Result<Loaded*> found = loaded(score);
    if (!found.has_value()) {
        DREAM_LOG_ERROR("Music: {}", found.error().message);
        return false;
    }
    if (found.value()->failed) {
        return false;
    }
    const bool same = m_score == score && m_piece == piece;
    m_score = std::string(score);
    m_piece = std::string(piece);
    const bool plays = m_module->play(found.value()->score, piece);
    if (!plays && !same) {
        DREAM_LOG_ERROR("Music: '{}' has no piece '{}'", score, piece);
    }
    return plays;
}

void Music::stop(float fade_seconds) {
    m_score.clear();
    m_piece.clear();
    if (m_module != nullptr) {
        m_module->stop(fade_seconds);
    }
}

void Music::set(std::string_view value, float to) {
    if (m_module != nullptr) {
        (void)m_module->set(value, to);
    }
}

void Music::update(float seconds) {
    if (m_module == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Music");
    for (const auto& [path, score] : m_scores) {
        if (score->asset == nullptr || score->asset.version() == score->version) {
            continue;
        }
        const core::Result<void> done = read(*score);
        if (!done.has_value()) {
            // It goes on as it was.
            DREAM_LOG_ERROR("Music: {}", done.error().message);
            continue;
        }
        score->failed = false;
        if (m_score == path) {
            (void)m_module->play(score->score, m_piece);
        }
    }
    m_clock += static_cast<double>(seconds);
    const double now = m_layers->timing() ? m_audio->device()->time() : m_clock;
    m_module->update(now, *m_layers);
    if (!m_layers->timing()) {
        m_layers->catch_up(now);
    }
}

std::string Music::describe() const {
    return m_module != nullptr ? m_module->describe() : std::string();
}

} // namespace dream::runtime
