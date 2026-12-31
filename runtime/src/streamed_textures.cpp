#include "dream/runtime/streamed_textures.h"

#include "dream/core/log.h"
#include "dream/core/profile.h"
#include "dream/runtime/model.h"
#include "dream/runtime/virtual_file_system.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <format>
#include <iterator>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace dream::runtime {
namespace {

constexpr std::uint64_t k_megabyte = std::uint64_t{1024} * 1024;
// Where the card doesn't say how much memory it has, such as on phones.
constexpr std::uint64_t k_unknown_budget = 512 * k_megabyte;
constexpr std::uint64_t k_least_budget = 64 * k_megabyte;
// How often the driver is asked how full the card is, in seconds.
constexpr double k_look_every = 0.5;
// How many rounds of changes `wait` waits for in a frame.
constexpr int k_most_rounds = 256;

struct Load {
    std::uint32_t number = 0;
    // Which use of the number it is for, as numbers are used again.
    std::uint64_t use = 0;
    std::uint32_t level = 0;
    std::string path;
    std::uint64_t offset = 0;
    std::uint64_t bytes = 0;
    // What it should be.
    rhi::TextureDesc desc;
};

struct Loaded {
    Load load;
    core::Result<texture_decoder::Decoded> texture;
};

// Reads and decodes on a thread of its own, one texture at a time.
class Loader {
public:
    Loader(rhi::Device& device, texture_decoder::TextureDecoder& decoder,
           const VirtualFileSystem& files)
        : m_device(device), m_decoder(decoder), m_files(files), m_thread([this] { work(); }) {}

    ~Loader() {
        {
            const std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_changed.notify_all();
        m_thread.join();
    }

    Loader(const Loader&) = delete;
    Loader& operator=(const Loader&) = delete;

    void add(Load load) {
        {
            const std::lock_guard lock(m_mutex);
            m_waiting.push_back(std::move(load));
            ++m_unanswered;
        }
        m_changed.notify_all();
    }

    // The next that is ready, or nothing. When it waits, nothing means there is none to wait for.
    std::optional<Loaded> take(bool wait) {
        std::unique_lock lock(m_mutex);
        if (wait) {
            m_changed.wait(lock, [this] { return !m_ready.empty() || m_unanswered == 0; });
        }
        if (m_ready.empty()) {
            return std::nullopt;
        }
        std::optional<Loaded> loaded(std::move(m_ready.front()));
        m_ready.pop_front();
        --m_unanswered;
        return loaded;
    }

private:
    core::Result<texture_decoder::Decoded> read(const Load& load) const {
        const core::Result<std::vector<std::byte>> file = m_files.read_part_on_any_thread(
            load.path, load.offset, static_cast<std::size_t>(load.bytes));
        if (!file.has_value()) {
            return file.error();
        }
        core::Result<texture_decoder::Decoded> decoded =
            m_decoder.decode_from(file.value(), m_device, load.level);
        if (!decoded.has_value()) {
            return decoded;
        }
        // The file may have changed since its model loaded.
        const rhi::TextureDesc& got = decoded.value().desc;
        if (got.width != load.desc.width || got.height != load.desc.height ||
            got.mip_levels != load.desc.mip_levels ||
            decoded.value().pixels.size() != rhi::texture_bytes(load.desc)) {
            return core::Error{core::ErrorCode::ParseError, "It isn't the texture it was"};
        }
        decoded.value().desc = load.desc;
        return decoded;
    }

    void work() {
        std::unique_lock lock(m_mutex);
        while (true) {
            m_changed.wait(lock, [this] { return m_stopping || !m_waiting.empty(); });
            if (m_stopping) {
                return;
            }
            Load load = std::move(m_waiting.front());
            m_waiting.pop_front();
            lock.unlock();
            core::Result<texture_decoder::Decoded> texture = read(load);
            lock.lock();
            m_ready.push_back(Loaded{.load = std::move(load), .texture = std::move(texture)});
            m_changed.notify_all();
        }
    }

    rhi::Device& m_device;
    texture_decoder::TextureDecoder& m_decoder;
    const VirtualFileSystem& m_files;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::deque<Load> m_waiting;
    std::deque<Loaded> m_ready;
    // Asked for and not taken.
    std::size_t m_unanswered = 0;
    bool m_stopping = false;
    // Last, so that all it uses is there.
    std::thread m_thread;
};

std::string_view without_scheme(std::string_view path) {
    constexpr std::string_view k_assets = "assets:/";
    return path.starts_with(k_assets) ? path.substr(k_assets.size()) : path;
}

} // namespace

core::Result<TextureStreamingOptions> read_texture_streaming_options(const core::Config& config) {
    const auto wrong = [](std::string message) {
        return core::Error{core::ErrorCode::InvalidArgument, std::move(message)};
    };
    TextureStreamingOptions options;
    const double budget = config.get_float("texture_streaming.budget_mb").value_or(0.0);
    if (!(budget >= 0.0 && budget <= 1'000'000.0)) {
        return wrong(std::format(
            "Setting 'texture_streaming.budget_mb' must be from 0 to 1000000, not {}", budget));
    }
    options.budget_bytes = static_cast<std::uint64_t>(budget * static_cast<double>(k_megabyte));
    const std::int64_t smallest =
        config.get_int("texture_streaming.smallest").value_or(options.smallest);
    if (smallest < 16 || smallest > 4096) {
        return wrong(std::format(
            "Setting 'texture_streaming.smallest' must be from 16 to 4096, not {}", smallest));
    }
    options.smallest = static_cast<std::uint32_t>(smallest);
    const double sharpness =
        config.get_float("texture_streaming.sharpness").value_or(options.sharpness);
    if (!(sharpness >= 0.1 && sharpness <= 8.0)) {
        return wrong(std::format(
            "Setting 'texture_streaming.sharpness' must be from 0.1 to 8, not {}", sharpness));
    }
    options.sharpness = static_cast<float>(sharpness);
    if (config.contains("texture_streaming.keep_whole")) {
        const auto models = config.get_string_list("texture_streaming.keep_whole");
        if (!models.has_value()) {
            return wrong("Setting 'texture_streaming.keep_whole' must be a list of models");
        }
        for (const std::string& model : *models) {
            options.keep_whole.emplace_back(without_scheme(model));
        }
    }
    if (config.contains("texture_streaming.wait")) {
        const std::optional<bool> wait = config.get_bool("texture_streaming.wait");
        if (!wait.has_value()) {
            return wrong("Setting 'texture_streaming.wait' must be true or false");
        }
        options.wait = *wait;
    }
    return options;
}

std::uint32_t kept_level_of(const rhi::TextureDesc& whole, std::uint32_t smallest) {
    const auto whole_blocks = [&](std::uint32_t level) {
        return rhi::mip_size(whole.width, level) % 4 == 0 &&
               rhi::mip_size(whole.height, level) % 4 == 0;
    };
    if (!whole_blocks(0)) {
        return 0;
    }
    std::uint32_t kept = 0;
    while (kept + 1 < whole.mip_levels && whole_blocks(kept + 1) &&
           rhi::mip_size(std::max(whole.width, whole.height), kept + 1) >= smallest) {
        ++kept;
    }
    return kept;
}

struct StreamedTextures::State {
    struct Texture {
        bool used = false;
        std::uint64_t use = 0;
        texture_streaming::TextureId id = 0;
        StreamedImage image;
        // In place of the small version, or none.
        std::optional<GpuTexture> sharper;
    };

    State(rhi::Device& device_, texture_decoder::TextureDecoder& decoder,
          const VirtualFileSystem& files,
          std::unique_ptr<texture_streaming::TextureStreamer> streamer_,
          TextureStreamingOptions options_)
        : device(device_), streamer(std::move(streamer_)), options(std::move(options_)),
          loader(device_, decoder, files) {}

    void remove(std::uint32_t number) {
        Texture& texture = textures[number];
        by_id[texture.id] = k_not_streamed;
        streamer->remove(texture.id);
        texture.used = false;
        texture.image = {};
        texture.sharper.reset();
    }

    void choose_budget(double seconds) {
        if (options.budget_bytes > 0) {
            budget = options.budget_bytes;
            return;
        }
        since_looked += seconds;
        if (budget > 0 && since_looked < k_look_every) {
            return;
        }
        since_looked = 0.0;
        const std::uint64_t memory = device.features().video_memory_bytes;
        budget = memory > 0 ? memory / 2 : k_unknown_budget;
        // Less where all else, other programs too, leaves less than that.
        if (const std::optional<rhi::MemoryUsage> usage = device.memory_usage();
            usage.has_value() && usage->budget_bytes > 0) {
            const std::uint64_t mine = std::min(streamer->report().bytes, usage->used_bytes);
            const std::uint64_t others = usage->used_bytes - mine;
            const std::uint64_t most = usage->budget_bytes / 10 * 9;
            budget = std::min(budget, most > others ? most - others : 0);
        }
        budget = std::max(budget, k_least_budget);
    }

    // Puts a texture that came in place. False when it was for one that is gone.
    bool place(Loaded loaded) {
        Texture& texture = textures[loaded.load.number];
        if (!texture.used || texture.use != loaded.load.use) {
            return false;
        }
        const auto fail = [&](const core::Error& error) {
            DREAM_LOG_WARNING("A texture of '{}' stays as sharp as it is: {}", loaded.load.path,
                              error.message);
            streamer->failed(texture.id);
        };
        if (!loaded.texture.has_value()) {
            fail(loaded.texture.error());
            return true;
        }
        const core::Result<rhi::TextureHandle> made =
            device.create_texture(loaded.texture.value().desc, loaded.texture.value().pixels);
        if (!made.has_value()) {
            fail(made.error());
            return true;
        }
        texture.sharper.reset();
        texture.sharper.emplace(device, made.value());
        streamer->arrived(texture.id);
        return true;
    }

    // Asks the module what to change, and starts it. Returns whether there was anything.
    bool ask(double seconds) {
        const auto changes = streamer->update(seconds, budget);
        for (const texture_streaming::Change& change : changes) {
            const std::uint32_t number = by_id[change.id];
            Texture& texture = textures[number];
            const StreamedImage& image = texture.image;
            if (change.from_level >= image.kept_level) {
                // The small version is there already.
                texture.sharper.reset();
                streamer->arrived(change.id);
                continue;
            }
            rhi::TextureDesc desc = image.whole;
            desc.width = rhi::mip_size(image.whole.width, change.from_level);
            desc.height = rhi::mip_size(image.whole.height, change.from_level);
            desc.mip_levels = image.whole.mip_levels - change.from_level;
            desc.generate_mipmaps = false;
            loader.add(Load{.number = number,
                            .use = texture.use,
                            .level = change.from_level,
                            .path = image.path,
                            .offset = image.offset,
                            .bytes = image.file_bytes[change.from_level],
                            .desc = desc});
        }
        return !changes.empty();
    }

    rhi::Device& device;
    std::unique_ptr<texture_streaming::TextureStreamer> streamer;
    TextureStreamingOptions options;
    std::vector<Texture> textures;
    // The texture that each of the module's numbers is.
    std::vector<std::uint32_t> by_id;
    std::uint64_t uses = 0;
    std::uint64_t budget = 0;
    double since_looked = 0.0;
    Loader loader;
};

StreamedTextures::Ticket::~Ticket() {
    if (const std::shared_ptr<State> state = m_state.lock()) {
        state->remove(m_number);
    }
}

StreamedTextures::StreamedTextures(rhi::Device& device, texture_decoder::TextureDecoder& decoder,
                                   const VirtualFileSystem& files,
                                   std::unique_ptr<texture_streaming::TextureStreamer> streamer,
                                   TextureStreamingOptions options)
    : m_state(std::make_shared<State>(device, decoder, files, std::move(streamer),
                                      std::move(options))) {}

StreamedTextures::~StreamedTextures() = default;

const TextureStreamingOptions& StreamedTextures::options() const noexcept {
    return m_state->options;
}

bool StreamedTextures::streams(std::string_view path) const {
    return std::ranges::find(m_state->options.keep_whole, without_scheme(path)) ==
           m_state->options.keep_whole.end();
}

StreamedTextures::Ticket StreamedTextures::add(StreamedImage image) {
    State& state = *m_state;
    auto free = std::ranges::find(state.textures, false, &State::Texture::used);
    if (free == state.textures.end()) {
        state.textures.emplace_back();
        free = std::prev(state.textures.end());
    }
    const auto number = static_cast<std::uint32_t>(free - state.textures.begin());
    free->used = true;
    free->use = ++state.uses;
    free->id = state.streamer->add(image.whole, image.kept_level);
    free->image = std::move(image);
    if (free->id >= state.by_id.size()) {
        state.by_id.resize(std::size_t{free->id} + 1, k_not_streamed);
    }
    state.by_id[free->id] = number;
    return Ticket(m_state, number);
}

bool StreamedTextures::gave(const Ticket& ticket) const noexcept {
    return !ticket.m_state.owner_before(m_state) && !m_state.owner_before(ticket.m_state);
}

void StreamedTextures::use(const StreamedMaterial& textures,
                           renderer::MeshMaterial& material) const {
    const std::array<rhi::TextureHandle*, 5> places{
        &material.base_color_texture, &material.normal_texture,
        &material.metallic_roughness_texture, &material.occlusion_texture,
        &material.emissive_texture};
    for (std::size_t index = 0; index < places.size(); ++index) {
        if (textures[index] != k_not_streamed) {
            const State::Texture& texture = m_state->textures[textures[index]];
            if (texture.sharper.has_value()) {
                *places[index] = texture.sharper->get();
            }
        }
    }
}

void StreamedTextures::need(const StreamedMaterial& textures, float texels, bool in_view) {
    for (const std::uint32_t number : textures) {
        if (number != k_not_streamed) {
            m_state->streamer->need(m_state->textures[number].id,
                                    texels * m_state->options.sharpness, in_view);
        }
    }
}

void StreamedTextures::update(double seconds) {
    DREAM_PROFILE_ZONE("Stream textures");
    State& state = *m_state;
    state.choose_budget(seconds);
    if (state.options.wait) {
        for (int round = 0; round < k_most_rounds; ++round) {
            const bool asked = state.ask(round == 0 ? seconds : 0.0);
            while (std::optional<Loaded> loaded = state.loader.take(true)) {
                state.place(std::move(*loaded));
            }
            if (!asked) {
                break;
            }
        }
    } else {
        // One a frame, as each takes the main thread some time to send to the card.
        while (std::optional<Loaded> loaded = state.loader.take(false)) {
            if (state.place(std::move(*loaded))) {
                break;
            }
        }
        state.ask(seconds);
    }
    const texture_streaming::Report now = report();
    DREAM_PROFILE_VALUE("Streamed textures MB", now.bytes / k_megabyte);
    DREAM_PROFILE_VALUE("Streamed textures loading", now.loading);
}

texture_streaming::Report StreamedTextures::report() const {
    return m_state->streamer->report();
}

std::uint64_t StreamedTextures::budget_bytes() const noexcept {
    return m_state->budget;
}

} // namespace dream::runtime
