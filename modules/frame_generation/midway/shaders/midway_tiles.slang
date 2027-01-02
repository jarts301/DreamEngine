// The second pass of making the picture between two frames (ADR 0204), with a pixel for each square
// of the scene: how the nearest surface in it moved. Something that moves is then found from
// outside its edge, where it will be halfway.

#include "midway_screen.slang"

struct TilesConstants {
    // xy: the scene's size in pixels. z: how many of them a square is across.
    float4 scene;
};

[[vk::push_constant]]
ConstantBuffer<TilesConstants> constants : register(b1);

// What midway_look.slang made of the frame. Texture slot 0.
[[vk::binding(1, 0)]]
Texture2D<float4> look : register(t0);

// How many places of a square are looked at, across and down.
static const int k_looks = 12;

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float2 corner = floor(input.position.xy) * constants.scene.z;
    const int2 last = int2(constants.scene.xy) - 1;
    float4 nearest = float4(0.0, 0.0, 1e9, 0.0);
    for (int y = 0; y < k_looks; ++y) {
        for (int x = 0; x < k_looks; ++x) {
            const float2 at = corner + (float2(x, y) + 0.5) * constants.scene.z / float(k_looks);
            const float4 there = look.Load(int3(min(int2(at), last), 0));
            if (there.z < nearest.z) {
                nearest = there;
            }
        }
    }
    return nearest;
}
