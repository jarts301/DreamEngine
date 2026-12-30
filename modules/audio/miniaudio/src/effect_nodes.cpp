#include "effect_nodes.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dream::modules {
namespace {

// Freeverb's lengths, in samples at 44.1 kHz, and how many more the right side has.
constexpr std::array<float, 8> k_repeats{1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
constexpr std::array<float, 4> k_blurs{556, 441, 341, 225};
constexpr float k_apart = 23.0f;
constexpr float k_into = 0.03f;
// How long a setting takes to change, in seconds.
constexpr float k_smooth = 0.03f;
// Anything above is as if nothing were muffled.
constexpr float k_all_of_it = 18000.0f;

// How much of the way to a new sample a filter that muffles above `hertz` goes.
float open_for(float hertz, float rate) {
    return hertz <= 0.0f || hertz >= k_all_of_it
               ? 1.0f
               : 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * std::max(hertz, 20.0f) / rate);
}

} // namespace

const ma_node_vtable EchoNode::k_table{&EchoNode::process, nullptr, 1, 1,
                                       MA_NODE_FLAG_CONTINUOUS_PROCESSING};
const ma_node_vtable EffectNode::k_table{&EffectNode::process, nullptr, 1, 2, 0};
const ma_node_vtable EffectNode::k_group_table{&EffectNode::process, nullptr, 2, 2, 0};

ma_result EchoNode::create(ma_engine& engine, ma_node* out) {
    const ma_uint32 channels = ma_engine_get_channels(&engine);
    m_channels = channels;
    m_rate = static_cast<float>(ma_engine_get_sample_rate(&engine));
    for (std::size_t side = 0; side < m_sides.size(); ++side) {
        const auto length = [&](float samples) {
            return static_cast<std::size_t>((samples + k_apart * static_cast<float>(side)) *
                                            m_rate / 44100.0f) +
                   1;
        };
        for (std::size_t i = 0; i < k_repeats.size(); ++i) {
            m_sides[side].repeats[i].kept.assign(length(k_repeats[i]), 0.0f);
        }
        for (std::size_t i = 0; i < k_blurs.size(); ++i) {
            m_sides[side].blurs[i].kept.assign(length(k_blurs[i]), 0.0f);
        }
    }
    ma_node_config config = ma_node_config_init();
    config.vtable = &k_table;
    config.pInputChannels = &channels;
    config.pOutputChannels = &channels;
    m_object.self = this;
    if (const ma_result result =
            ma_node_init(ma_engine_get_node_graph(&engine), &config, nullptr, &m_object);
        result != MA_SUCCESS) {
        return result;
    }
    m_created = true;
    return ma_node_attach_output_bus(&m_object, 0, out, 0);
}

void EchoNode::release() {
    if (m_created) {
        ma_node_uninit(&m_object, nullptr);
        m_created = false;
    }
}

void EchoNode::set(const audio::Echo& echo) {
    m_seconds.store(std::clamp(echo.seconds, 0.05f, 20.0f), std::memory_order_relaxed);
    m_softness.store(std::clamp(echo.softness, 0.0f, 1.0f), std::memory_order_relaxed);
}

void EchoNode::process(ma_node* node, const float** in, ma_uint32* /*frames_in*/, float** out,
                       ma_uint32* frames_out) {
    // Nothing comes in while no sound sends to it.
    static_cast<Object*>(node)->self->mix(in != nullptr ? in[0] : nullptr, out[0], *frames_out);
}

void EchoNode::mix(const float* in, float* out, std::size_t frames) {
    const float seconds = m_seconds.load(std::memory_order_relaxed);
    if (in != nullptr && std::any_of(in, in + frames * m_channels,
                                     [](float sample) { return std::abs(sample) > 1e-6f; })) {
        m_left = static_cast<std::size_t>((seconds + 0.2f) * m_rate);
    }
    if (m_left == 0) {
        std::fill(out, out + frames * m_channels, 0.0f);
        return;
    }
    m_left -= std::min(m_left, frames);

    // How much is left after each time around, for it to be a thousandth after `seconds`.
    std::array<float, 8> again{};
    for (std::size_t i = 0; i < again.size(); ++i) {
        again[i] = std::pow(0.001f, k_repeats[i] / 44100.0f / seconds);
    }
    const float dull = m_softness.load(std::memory_order_relaxed) * 0.7f;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const float* const now = in != nullptr ? in + frame * m_channels : nullptr;
        float* const to = out + frame * m_channels;
        for (std::size_t channel = 0; channel < m_channels; ++channel) {
            to[channel] = 0.0f;
        }
        const float left = now != nullptr ? now[0] : 0.0f;
        const float right = now != nullptr ? now[m_channels > 1 ? 1 : 0] : 0.0f;
        const float input = (left + right) * k_into;
        for (std::size_t s = 0; s < std::min<std::size_t>(m_channels, 2); ++s) {
            Side& side = m_sides[s];
            float sum = 0.0f;
            for (std::size_t i = 0; i < side.repeats.size(); ++i) {
                Loop& loop = side.repeats[i];
                const float kept = loop.kept[loop.at];
                loop.low = kept + (loop.low - kept) * dull;
                // Numbers too small to hear are slow to work with.
                loop.kept[loop.at] =
                    input + (std::abs(loop.low) > 1e-15f ? loop.low : 0.0f) * again[i];
                loop.at = loop.at + 1 == loop.kept.size() ? 0 : loop.at + 1;
                sum += kept;
            }
            for (Loop& loop : side.blurs) {
                const float kept = loop.kept[loop.at];
                loop.kept[loop.at] = sum + kept * 0.5f;
                loop.at = loop.at + 1 == loop.kept.size() ? 0 : loop.at + 1;
                sum = kept - sum;
            }
            to[s] = sum;
        }
    }
    if (m_left == 0) {
        // So that it doesn't go on from here the next time.
        for (Side& side : m_sides) {
            for (Loop& loop : side.repeats) {
                std::ranges::fill(loop.kept, 0.0f);
                loop.low = 0.0f;
            }
            for (Loop& loop : side.blurs) {
                std::ranges::fill(loop.kept, 0.0f);
            }
        }
    }
}

EffectNode::~EffectNode() {
    if (m_created) {
        ma_node_uninit(&m_object, nullptr);
    }
}

ma_result EffectNode::create(ma_engine& engine, ma_node* from, ma_node* sent, ma_node* out,
                             ma_node* echo) {
    const ma_uint32 channels = ma_engine_get_channels(&engine);
    m_channels = channels;
    m_rate = static_cast<float>(ma_engine_get_sample_rate(&engine));
    m_volume_now = m_volume.load(std::memory_order_relaxed);
    m_open_now = open_for(m_low_pass.load(std::memory_order_relaxed), m_rate);
    m_echo_now = m_echo.load(std::memory_order_relaxed);

    const std::array<ma_uint32, 2> both{channels, channels};
    m_takes_echo = sent != nullptr;
    m_sound.assign(channels, {});
    m_sent.assign(m_takes_echo ? channels : 0, {});
    ma_node_config config = ma_node_config_init();
    config.vtable = m_takes_echo ? &k_group_table : &k_table;
    config.pInputChannels = both.data();
    config.pOutputChannels = both.data();
    m_object.self = this;
    if (const ma_result result =
            ma_node_init(ma_engine_get_node_graph(&engine), &config, nullptr, &m_object);
        result != MA_SUCCESS) {
        return result;
    }
    m_created = true;
    if (const ma_result result = ma_node_attach_output_bus(&m_object, 0, out, 0);
        result != MA_SUCCESS) {
        return result;
    }
    if (const ma_result result = ma_node_attach_output_bus(&m_object, 1, echo, 0);
        result != MA_SUCCESS) {
        return result;
    }
    if (m_takes_echo) {
        if (const ma_result result = ma_node_attach_output_bus(sent, 0, &m_object, 1);
            result != MA_SUCCESS) {
            return result;
        }
    }
    return ma_node_attach_output_bus(from, 0, &m_object, 0);
}

void EffectNode::set(const audio::Effect& effect) {
    m_volume.store(std::max(effect.volume, 0.0f), std::memory_order_relaxed);
    m_low_pass.store(effect.low_pass, std::memory_order_relaxed);
    m_echo.store(std::max(effect.echo, 0.0f), std::memory_order_relaxed);
}

void EffectNode::process(ma_node* node, const float** in, ma_uint32* /*frames_in*/, float** out,
                         ma_uint32* frames_out) {
    EffectNode& self = *static_cast<Object*>(node)->self;
    self.mix(in[0], self.m_takes_echo ? in[1] : nullptr, out[0], out[1], *frames_out);
}

void EffectNode::mix(const float* in, const float* sent_in, float* dry, float* echo,
                     std::size_t frames) {
    const float volume = m_volume.load(std::memory_order_relaxed);
    const float open = open_for(m_low_pass.load(std::memory_order_relaxed), m_rate);
    const float sent = m_echo.load(std::memory_order_relaxed);
    const float step = 1.0f - std::exp(-1.0f / (k_smooth * m_rate));
    // Twice, for it to muffle as much as a wall does.
    const auto muffled = [this](Kept& kept, std::size_t channel, float sample) {
        auto& [first, second] = kept[channel];
        first += (sample - first) * m_open_now + 1e-18f;
        second += (first - second) * m_open_now;
        return second * m_volume_now;
    };
    for (std::size_t frame = 0; frame < frames; ++frame) {
        m_volume_now += (volume - m_volume_now) * step;
        m_open_now += (open - m_open_now) * step;
        m_echo_now += (sent - m_echo_now) * step;
        for (std::size_t channel = 0; channel < m_channels; ++channel) {
            const std::size_t at = frame * m_channels + channel;
            dry[at] = muffled(m_sound, channel, in[at]);
            echo[at] = dry[at] * m_echo_now;
            if (sent_in != nullptr) {
                echo[at] += muffled(m_sent, channel, sent_in[at]);
            }
        }
    }
}

} // namespace dream::modules
