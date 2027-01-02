// Draws the picture between two frames (ADR 0204). Each pixel looks for the surface that is there
// halfway: one that is half its movement away in this frame, and the other half in the last one. Of
// several, the nearest hides the others. Its color is the mean of both frames', or that of the one
// frame in which nothing hid it.

#include "midway_screen.slang"

struct DrawConstants {
    // xy: the scene's size in pixels. z: how many of them a square is across.
    float4 scene;
    // xy: the pictures' size in pixels.
    float4 picture;
};

[[vk::push_constant]]
ConstantBuffer<DrawConstants> constants : register(b1);

// What midway_look.slang made of this frame, and of the last one. Texture slots 0 and 3.
[[vk::binding(1, 0)]]
Texture2D<float4> look : register(t0);
[[vk::binding(4, 0)]]
Texture2D<float4> last_look : register(t3);
// What midway_tiles.slang made of this frame. Texture slot 4.
[[vk::binding(5, 0)]]
Texture2D<float4> tiles : register(t4);
// The pictures of this frame, and of the last one. Texture slots 8 and 9.
[[vk::binding(14, 0)]]
Sampler2D picture : register(t12) : register(s8);
[[vk::binding(15, 0)]]
Sampler2D last_picture : register(t13) : register(s9);

// How many pixels off a surface may be from where it was looked for.
static const float k_close = 1.0;

int3 texel_at(float2 uv) {
    return int3(clamp(int2(uv * constants.scene.xy), int2(0, 0), int2(constants.scene.xy) - 1), 0);
}

bool on_screen(float2 uv) {
    return all(uv >= 0.0) && all(uv <= 1.0);
}

// Whether something clearly nearer than `distance` covers this place, or touches it: its color is
// then mixed with that of the edge.
bool covered(Texture2D<float4> from, float2 uv, float distance) {
    const float2 pixel = 1.0 / constants.scene.xy;
    float nearest = from.Load(texel_at(uv)).z;
    nearest = min(nearest, from.Load(texel_at(uv + float2(-1.0, -1.0) * pixel)).z);
    nearest = min(nearest, from.Load(texel_at(uv + float2(1.0, -1.0) * pixel)).z);
    nearest = min(nearest, from.Load(texel_at(uv + float2(-1.0, 1.0) * pixel)).z);
    nearest = min(nearest, from.Load(texel_at(uv + float2(1.0, 1.0) * pixel)).z);
    return distance > nearest * 1.05 + 0.05;
}

struct Found {
    // Where the surface is in this frame, and what the first pass found there.
    float2 uv;
    float4 look;
    bool any;
};

// Starts from a movement that something around here has, and follows it to the surface that is at
// `uv` halfway. Keeps the nearest found.
void follow(float2 uv, float2 moved, inout Found nearest) {
    float2 at = uv - 0.5 * moved;
    float4 there = look.Load(texel_at(at));
    for (int step = 0; step < 2; ++step) {
        const float2 better = uv - 0.5 * there.xy;
        if (length((better - at) * constants.picture.xy) <= k_close) {
            if (on_screen(better) && (!nearest.any || there.z < nearest.look.z)) {
                nearest.uv = better;
                nearest.look = there;
                nearest.any = true;
            }
            return;
        }
        at = better;
        there = look.Load(texel_at(at));
    }
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float2 uv = input.uv;
    Found found;
    found.uv = uv;
    found.look = float4(0.0, 0.0, 0.0, 0.0);
    found.any = false;

    const float2 own = look.Load(texel_at(uv)).xy;
    follow(uv, own, found);
    const int2 tile = int2(uv * constants.scene.xy / constants.scene.z);
    const int2 last_tile = int2(ceil(constants.scene.xy / constants.scene.z)) - 1;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const float2 moved =
                tiles.Load(int3(clamp(tile + int2(x, y), int2(0, 0), last_tile), 0)).xy;
            // What moves as this pixel does was followed already.
            if (length((moved - own) * constants.picture.xy) > k_close) {
                follow(uv, moved, found);
            }
        }
    }

    if (found.any) {
        const float2 before = found.uv + found.look.xy;
        const bool now_covered = covered(look, found.uv, found.look.z);
        const bool before_covered =
            !on_screen(before) || covered(last_look, before, found.look.w);
        // How much the last frame's color counts.
        const float share = now_covered == before_covered ? (on_screen(before) ? 0.5 : 0.0)
                            : before_covered              ? 0.0
                                                          : 1.0;
        const float3 now = picture.SampleLevel(found.uv, 0.0).rgb;
        return float4(lerp(now, last_picture.SampleLevel(before, 0.0).rgb, share), 1.0);
    }

    // Nothing of this frame is there halfway: what this frame hides, or what left the screen. The
    // last one still shows it, and it most likely goes on as it moved then.
    float2 before = uv + 0.5 * last_look.Load(texel_at(uv)).xy;
    before = uv + 0.5 * last_look.Load(texel_at(before)).xy;
    return float4(last_picture.SampleLevel(clamp(before, 0.0, 1.0), 0.0).rgb, 1.0);
}
