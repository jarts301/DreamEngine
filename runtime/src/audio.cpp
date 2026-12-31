#include "dream/runtime/audio.h"

#include "dream/core/log.h"
#include "dream/core/math/matrix.h"
#include "dream/core/profile.h"
#include "dream/runtime/acoustics.h"
#include "dream/runtime/app.h"
#include "dream/runtime/scene_loader.h"

#include <algorithm>
#include <format>
#include <string>

namespace dream::runtime {
namespace {

constexpr std::size_t k_stream_threshold_bytes = 256 * 1024;

// The bus of this name, or nothing.
std::optional<audio::Bus> bus_named(std::string_view name) {
    return name == "effects"     ? std::optional(audio::Bus::Effects)
           : name == "music"     ? std::optional(audio::Bus::Music)
           : name == "interface" ? std::optional(audio::Bus::Interface)
                                 : std::nullopt;
}

struct NamedGroup {
    std::string name;
    audio::GroupHandle handle;
    audio::Bus bus = audio::Bus::Effects;
};

core::Result<void> read_audio_source(ComponentContext& context,
                                     const std::vector<NamedGroup>& groups) {
    const ComponentData& data = context.data;
    if (core::Result<void> known =
            data.check_keys({"sound", "bus", "group", "volume", "pitch", "loop", "autoplay",
                             "spatial", "min_distance", "max_distance"});
        !known.has_value()) {
        return known;
    }

    AudioSource source;
    const core::Result<std::string> path = data.text("sound");
    if (!path.has_value()) {
        return path.error();
    }
    const core::Result<std::string> bus = data.text("bus", "effects");
    if (!bus.has_value()) {
        return bus.error();
    }
    const std::optional<audio::Bus> known_bus = bus_named(bus.value());
    if (!known_bus.has_value()) {
        return scene_error(std::format("unknown bus '{}'", bus.value()));
    }
    source.desc.bus = *known_bus;
    if (data.has("group")) {
        const core::Result<std::string> group = data.text("group");
        if (!group.has_value()) {
            return group.error();
        }
        const auto found = std::ranges::find(groups, group.value(), &NamedGroup::name);
        if (found == groups.end()) {
            return scene_error(
                std::format("no group named '{}' in the setting 'audio.groups'", group.value()));
        }
        source.desc.bus = found->bus;
        source.desc.group = found->handle;
    }

    const auto number = [&](std::string_view key, float& target) -> core::Result<void> {
        const core::Result<float> value = data.number(key, target);
        if (!value.has_value()) {
            return value.error();
        }
        target = value.value();
        return {};
    };
    const auto flag = [&](std::string_view key, bool& target) -> core::Result<void> {
        const core::Result<bool> value = data.flag(key, target);
        if (!value.has_value()) {
            return value.error();
        }
        target = value.value();
        return {};
    };
    for (const core::Result<void>& read :
         {number("volume", source.desc.volume), number("pitch", source.desc.pitch),
          number("min_distance", source.desc.min_distance),
          number("max_distance", source.desc.max_distance), flag("loop", source.desc.looping),
          flag("autoplay", source.autoplay), flag("spatial", source.spatial)}) {
        if (!read.has_value()) {
            return read;
        }
    }

    core::Result<AssetRef<SoundAsset>> sound = context.assets.load<SoundAsset>(path.value());
    if (!sound.has_value()) {
        return sound.error();
    }
    source.sound = std::move(sound).value();
    context.world.registry().emplace_or_replace<AudioSource>(context.entity, std::move(source));
    return {};
}

core::Result<void> read_audio_listener(ComponentContext& context) {
    if (core::Result<void> known = context.data.check_keys({}); !known.has_value()) {
        return known;
    }
    context.world.registry().emplace_or_replace<AudioListener>(context.entity);
    return {};
}

} // namespace

Audio::~Audio() {
    m_subscriptions.clear();
    if (m_acoustics != nullptr) {
        m_acoustics->m_audio = nullptr;
    }
    if (m_device != nullptr) {
        for (const auto& [entity, voice] : m_source_voices) {
            m_device->stop(voice);
        }
    }
}

core::Result<void> Audio::create_groups(const App& app) {
    m_groups.clear();
    const core::Config& config = app.config();
    bool lacking = false;
    for (const std::string_view name : config.tables_in("audio.groups")) {
        const std::string table = std::format("audio.groups.{}", name);
        Group group;
        for (const std::string_view key : config.keys_in(table)) {
            const std::string full = std::format("{}.{}", table, key);
            if (key == "bus") {
                const auto bus = bus_named(config.get_string(full).value_or(""));
                if (!bus.has_value()) {
                    return core::Error{core::ErrorCode::InvalidArgument,
                                       std::format("Setting '{}' must be \"effects\", \"music\" "
                                                   "or \"interface\"",
                                                   full)};
                }
                group.bus = *bus;
            } else if (key == "volume") {
                const auto volume = config.get_float(full);
                if (!volume.has_value() || !(*volume >= 0.0)) {
                    return core::Error{
                        core::ErrorCode::InvalidArgument,
                        std::format("Setting '{}' must be a number of 0 or more", full)};
                }
                group.volume = static_cast<float>(*volume);
            } else {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("There is no setting '{}'", full)};
            }
        }
        if (const auto made = m_device->create_group(group.bus); made.has_value()) {
            group.handle = made.value();
            m_device->fade_group(group.handle, group.volume, 0.0f);
        } else {
            lacking = true;
        }
        m_groups.emplace(name, group);
    }
    if (lacking) {
        DREAM_LOG_WARNING("Audio: this module has no groups, so what is in one plays on its bus");
    }
    return {};
}

core::Result<void> Audio::initialize(App& app) {
    core::Result<std::unique_ptr<audio::AudioDevice>> backend =
        app.create_module<audio::AudioDevice>();
    if (!backend.has_value()) {
        return backend.error();
    }
    return initialize(app, std::move(backend).value());
}

core::Result<void> Audio::initialize(App& app, std::unique_ptr<audio::AudioDevice> backend) {
    if (backend == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "Audio needs a backend"};
    }
    m_device = std::move(backend);
    for (std::size_t bus = 0; bus < m_bus_volumes.size(); ++bus) {
        m_bus_volumes[bus] = m_device->bus_volume(static_cast<audio::Bus>(bus));
    }
    m_muted = false;
    if (app.config().contains("audio.muted")) {
        const std::optional<bool> muted = app.config().get_bool("audio.muted");
        if (!muted.has_value()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               "Setting 'audio.muted' must be true or false"};
        }
        m_muted = *muted;
    }
    if (m_muted) {
        DREAM_LOG_INFO("Audio is muted by the project configuration");
    }

    constexpr std::pair<const char*, audio::Bus> k_buses[] = {
        {"audio.effects_volume", audio::Bus::Effects},
        {"audio.music_volume", audio::Bus::Music},
        {"audio.interface_volume", audio::Bus::Interface},
    };
    for (const auto& [key, bus] : k_buses) {
        if (app.config().contains(key)) {
            const std::optional<double> volume = app.config().get_float(key);
            if (!volume.has_value() || *volume < 0.0) {
                return core::Error{core::ErrorCode::InvalidArgument,
                                   std::format("Setting '{}' must be a number of 0 or more", key)};
            }
            m_bus_volumes[static_cast<std::size_t>(bus)] = static_cast<float>(*volume);
        }
    }
    for (std::size_t bus = 0; bus < m_bus_volumes.size(); ++bus) {
        m_device->set_bus_volume(static_cast<audio::Bus>(bus), m_muted ? 0.0f : m_bus_volumes[bus]);
    }

    audio::AudioDevice* const device = m_device.get();
    app.assets().register_background_loader<SoundAsset>(
        [device](AssetPrepareContext& context) -> core::Result<AssetFinisher<SoundAsset>> {
            auto file = context.files.read(context.path);
            if (!file.has_value()) {
                return file.error();
            }
            return AssetFinisher<SoundAsset>(
                [device,
                 data = std::make_shared<const std::vector<std::byte>>(std::move(file).value())](
                    AssetLoadContext& loading) -> core::Result<std::optional<SoundAsset>> {
                    const bool stream = data->size() > k_stream_threshold_bytes;
                    const core::Result<audio::SoundHandle> sound =
                        device->create_sound(*data, stream);
                    if (!sound.has_value()) {
                        return core::Error{sound.error().code, std::format("'{}': {}", loading.path,
                                                                           sound.error().message)};
                    }
                    return std::optional<SoundAsset>(SoundAsset(*device, sound.value()));
                });
        });
    if (core::Result<void> groups = create_groups(app); !groups.has_value()) {
        return groups;
    }
    std::vector<NamedGroup> named;
    for (const auto& [name, group] : m_groups) {
        named.push_back({name, group.handle, group.bus});
    }
    app.scenes().register_component("audio_source", [named](ComponentContext& context) {
        return read_audio_source(context, named);
    });
    app.scenes().register_component("audio_listener", &read_audio_listener);

    m_subscriptions.push_back(
        app.events().subscribe<platform::AppPaused>([device](const platform::AppPaused&) {
            device->suspend();
        }));
    m_subscriptions.push_back(
        app.events().subscribe<platform::AppResumed>([device](const platform::AppResumed&) {
            device->resume();
        }));
    return {};
}

void Audio::update(const World* world, float seconds) {
    if (m_device == nullptr) {
        return;
    }
    DREAM_PROFILE_ZONE("Audio update");

    // Voices started for another world's sources are stopped.
    const std::uint64_t world_id = world != nullptr ? world->id() : 0;
    if (world_id != m_last_world) {
        for (const auto& [entity, voice] : m_source_voices) {
            m_device->stop(voice);
        }
        m_source_voices.clear();
        m_last_world = world_id;
    }

    if (world != nullptr) {
        const Registry& registry = world->registry();

        const auto listeners = registry.view<const AudioListener, const WorldTransform>();
        if (const Entity listener = listeners.front(); listener != k_no_entity) {
            const core::Mat4& matrix = listeners.get<const WorldTransform>(listener).matrix;
            m_device->set_listener(
                core::transform_point(matrix, core::Vec3{}),
                core::transform_direction(matrix, core::Vec3{0.0f, 0.0f, -1.0f}),
                core::transform_direction(matrix, core::Vec3{0.0f, 1.0f, 0.0f}));
        }

        for (auto it = m_source_voices.begin(); it != m_source_voices.end();) {
            if (!registry.valid(it->first) || !registry.all_of<AudioSource>(it->first)) {
                m_device->stop(it->second);
                it = m_source_voices.erase(it);
            } else {
                ++it;
            }
        }

        // Which sources have started is kept here, so the components stay plain settings.
        for (const auto [entity, source, transform] :
             registry.view<const AudioSource, const WorldTransform>().each()) {
            const core::Vec3 position = core::transform_point(transform.matrix, core::Vec3{});
            const auto playing = m_source_voices.find(entity);
            if (playing != m_source_voices.end()) {
                if (source.spatial) {
                    move(playing->second, position);
                }
                continue;
            }
            if (!source.autoplay || source.sound == nullptr) {
                continue;
            }
            audio::PlayDesc desc = source.desc;
            if (source.spatial) {
                desc.position = position;
            }
            const core::Result<audio::VoiceHandle> voice = start(source.sound->get(), desc);
            if (voice.has_value()) {
                m_source_voices.emplace(entity, voice.value());
            } else {
                DREAM_LOG_WARNING("Audio: entity {}'s sound: {}", entt::to_integral(entity),
                                  voice.error().message);
                m_source_voices.emplace(entity, audio::VoiceHandle{});
            }
        }
    }

    if (!m_placed.empty()) {
        std::erase_if(m_placed,
                      [&](const Placed& placed) { return !m_device->is_playing(placed.voice); });
    }
    if (m_acoustics != nullptr) {
        m_acoustics->place(world, seconds);
    }
    m_device->update();
    DREAM_PROFILE_VALUE("Audio voices", m_device->voice_count());
}

core::Result<audio::VoiceHandle> Audio::start(audio::SoundHandle sound, audio::PlayDesc desc) {
    if (!desc.position.has_value()) {
        return m_device->play(sound, desc);
    }
    const core::Vec3 position = *desc.position;
    if (m_acoustics != nullptr) {
        // From its first moment on, rather than from the next update.
        m_acoustics->begin(desc);
    }
    core::Result<audio::VoiceHandle> voice = m_device->play(sound, desc);
    if (voice.has_value()) {
        m_placed.push_back({voice.value(), position});
    }
    return voice;
}

void Audio::move(audio::VoiceHandle voice, core::Vec3 position) {
    if (m_device == nullptr) {
        return;
    }
    const auto found = std::ranges::find(m_placed, voice, &Placed::voice);
    if (found != m_placed.end()) {
        found->position = position;
    }
    // Otherwise Acoustics says from where it is heard.
    if (m_acoustics == nullptr) {
        m_device->set_position(voice, position);
    }
}

audio::GroupHandle Audio::group(std::string_view name) const {
    const auto found = m_groups.find(name);
    if (found == m_groups.end()) {
        DREAM_LOG_WARNING("Audio: there is no group '{}' in the setting 'audio.groups'", name);
        return {};
    }
    return found->second.handle;
}

void Audio::fade_group(audio::GroupHandle group, float level, float seconds) {
    for (const auto& [name, known] : m_groups) {
        if (known.handle == group && group.is_valid()) {
            m_device->fade_group(group, known.volume * level, seconds);
        }
    }
}

void Audio::set_group_effect(audio::GroupHandle group, const audio::Effect& effect) {
    if (m_device != nullptr) {
        m_device->set_group_effect(group, effect);
    }
}

void Audio::pause_group(audio::GroupHandle group, bool paused) {
    if (m_device != nullptr) {
        m_device->set_group_paused(group, paused);
    }
}

audio::VoiceHandle Audio::play(const AssetRef<SoundAsset>& sound, const audio::PlayDesc& desc) {
    if (m_device == nullptr || sound == nullptr) {
        return {};
    }
    const core::Result<audio::VoiceHandle> voice = start(sound->get(), desc);
    return voice.has_value() ? voice.value() : audio::VoiceHandle{};
}

audio::VoiceHandle Audio::play_at(const AssetRef<SoundAsset>& sound, core::Vec3 position,
                                  audio::PlayDesc desc) {
    desc.position = position;
    return play(sound, desc);
}

audio::VoiceHandle Audio::source_voice(Entity entity) const {
    const auto found = m_source_voices.find(entity);
    return found == m_source_voices.end() ? audio::VoiceHandle{} : found->second;
}

void Audio::stop(audio::VoiceHandle voice) {
    if (m_device != nullptr) {
        m_device->stop(voice);
    }
}

void Audio::set_bus_volume(audio::Bus bus, float volume) {
    if (m_device == nullptr || bus >= audio::Bus::Count) {
        return;
    }
    m_bus_volumes[static_cast<std::size_t>(bus)] = volume;
    m_device->set_bus_volume(bus, m_muted ? 0.0f : volume);
}

float Audio::bus_volume(audio::Bus bus) const {
    if (m_device == nullptr || bus >= audio::Bus::Count) {
        return 0.0f;
    }
    return m_bus_volumes[static_cast<std::size_t>(bus)];
}

} // namespace dream::runtime
