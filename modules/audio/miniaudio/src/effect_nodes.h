#pragma once

#include "dream/audio/audio.h"

#include <miniaudio.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <vector>

namespace dream::modules {

// Echoes what the sounds send to it, by Schroeder's method with the lengths of Freeverb, which is
// in the public domain: eight loops side by side that repeat it, and four that blur the repeats.
class EchoNode {
public:
    EchoNode() = default;
    EchoNode(const EchoNode&) = delete;
    EchoNode& operator=(const EchoNode&) = delete;
    ~EchoNode() {
        release();
    }

    [[nodiscard]] ma_result create(ma_engine& engine, ma_node* out);
    // Must come before the engine is gone.
    void release();
    void set(const audio::Echo& echo);

    [[nodiscard]] ma_node* node() noexcept {
        return &m_object;
    }

private:
    struct Loop {
        std::vector<float> kept;
        std::size_t at = 0;
        float low = 0.0f;
    };
    struct Side {
        std::array<Loop, 8> repeats;
        std::array<Loop, 4> blurs;
    };
    // miniaudio hands back a pointer to the base, which must be the first member.
    struct Object {
        ma_node_base base;
        EchoNode* self = nullptr;
    };

    static void process(ma_node* node, const float** in, ma_uint32* frames_in, float** out,
                        ma_uint32* frames_out);
    void mix(const float* in, float* out, std::size_t frames);

    static const ma_node_vtable k_table;

    Object m_object{};
    bool m_created = false;
    std::size_t m_channels = 2;
    float m_rate = 48000.0f;
    std::array<Side, 2> m_sides;
    // How many frames until it has died away, once nothing comes in.
    std::size_t m_left = 0;
    // Written by the game's thread, and read by that of the output.
    std::atomic<float> m_seconds{1.0f};
    std::atomic<float> m_softness{0.5f};
};

// Turns what goes through it down, muffles it, and sends some of it to the echo. It goes from one
// setting to the next smoothly, as a jump is heard as a click.
class EffectNode {
public:
    EffectNode() = default;
    EffectNode(const EffectNode&) = delete;
    EffectNode& operator=(const EffectNode&) = delete;
    ~EffectNode();

    // Goes between `from` and `out`, starting with what was set so far. What is to echo goes to
    // `echo`, along with `sent`, if any: what voices in a group send, for the group to change too.
    [[nodiscard]] ma_result create(ma_engine& engine, ma_node* from, ma_node* sent, ma_node* out,
                                   ma_node* echo);
    void set(const audio::Effect& effect);

    [[nodiscard]] bool created() const noexcept {
        return m_created;
    }

private:
    struct Object {
        ma_node_base base;
        EffectNode* self = nullptr;
    };

    static void process(ma_node* node, const float** in, ma_uint32* frames_in, float** out,
                        ma_uint32* frames_out);
    void mix(const float* in, const float* sent, float* dry, float* echo, std::size_t frames);

    // For a voice, and for a group.
    static const ma_node_vtable k_table;
    static const ma_node_vtable k_group_table;

    Object m_object{};
    bool m_created = false;
    bool m_takes_echo = false;
    std::size_t m_channels = 2;
    float m_rate = 48000.0f;
    // Written by the game's thread, and read by that of the output.
    std::atomic<float> m_volume{1.0f};
    std::atomic<float> m_low_pass{0.0f};
    std::atomic<float> m_echo{0.0f};
    // Where each is on its way there.
    float m_volume_now = 1.0f;
    float m_open_now = 1.0f;
    float m_echo_now = 0.0f;
    // What is kept of the tones so far: of the sound, and of what is sent.
    using Kept = std::vector<std::array<float, 2>>;
    Kept m_sound;
    Kept m_sent;
};

} // namespace dream::modules
