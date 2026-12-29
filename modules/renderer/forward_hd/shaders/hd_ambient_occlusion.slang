// How much of the light from all around reaches each point, for the 'forward_hd' renderer (ADR
// 0163): ground-truth ambient occlusion, by Jimenez and others. Along lines through the pixel on
// screen, it finds the highest that what is near rises on each side, and adds up the light, weighed
// by how it falls on the surface, that comes in between. At half the scene's size across and down.
// Output is 1 where everything reaches, 0 where nothing does.

#include "screen.slang"

// hd_prepass.slang's: the normal is in z and w. Texture slot 3.
[[vk::binding(4, 0)]]
Texture2D<float4> scene_motion : register(t3);

static const float k_pi = 3.14159265;
static const int k_lines = 2;
static const int k_steps = 5;

float3 unfolded(float2 p) {
    float3 n = float3(p, 1.0 - abs(p.x) - abs(p.y));
    const float under = saturate(-n.z);
    n.x += n.x >= 0.0 ? -under : under;
    n.y += n.y >= 0.0 ? -under : under;
    return normalize(n);
}

// The highest that anything rises along one side of a line, as a cosine from the way to the camera.
float horizon(float2 uv, float2 toward, float jitter, float3 position, float3 to_camera,
              float lowest) {
    const float reach = screen.occlusion.x;
    float highest = lowest;
    for (int index = 0; index < k_steps; ++index) {
        // Closer together near the pixel, where small things hide most.
        const float along = (float(index) + jitter) / float(k_steps);
        const float2 at = uv + toward * (along * along + 0.004);
        if (any(at < 0.0) || any(at > 1.0)) {
            break;
        }
        const int2 texel = texel_at(at);
        const float depth = depth_at(texel);
        if (depth >= 1.0) {
            continue;
        }
        const float3 away = world_at(uv_of(texel), depth) - position;
        const float distance = max(length(away), 1e-5);
        // What is farther counts for less, down to nothing where the reach ends.
        const float weight = saturate(1.0 - (distance * distance) / (reach * reach));
        highest = max(highest, lerp(lowest, dot(away / distance, to_camera), weight));
    }
    return highest;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const int2 texel = texel_at(input.uv);
    const float depth = depth_at(texel);
    if (depth >= 1.0) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    const float2 uv = uv_of(texel);
    const float3 normal = unfolded(scene_motion.Load(int3(texel, 0)).zw);
    float3 position = world_at(uv, depth);
    const float distance = distance_of(depth);
    // A little toward the camera, so that depth's own steps don't rise over a flat surface.
    const float3 to_camera = normalize(screen.eye.xyz - position);
    position += to_camera * (distance * 0.001);

    // The reach on screen, at most a fifth of its height: beyond, steps would miss too much.
    const float2 scale = float2(screen.right.w, screen.up.w) * (screen.occlusion.x / distance);
    const float2 radius = scale * min(1.0, 0.2 / max(scale.y, 1e-6));
    if (radius.y * screen.size.y < 1.5) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }

    // Interleaved gradient noise, moved each frame when temporal anti-aliasing averages frames.
    const float2 pixel = floor(input.uv * screen.size.zw) + 5.588238 * screen.occlusion.z;
    const float noise = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
    const float step_noise = frac(noise * 7.0 + 0.618034 * screen.occlusion.z);

    float light = 0.0;
    for (int index = 0; index < k_lines; ++index) {
        const float angle = (float(index) + noise) * k_pi / float(k_lines);
        const float2 way = float2(cos(angle), sin(angle));
        // The plane through the line and the camera, and the normal's part in it.
        const float3 along = screen.right.xyz * way.x + screen.up.xyz * way.y;
        const float3 flat_along = along - to_camera * dot(along, to_camera);
        const float3 across = normalize(cross(flat_along, to_camera));
        const float3 in_plane = normal - across * dot(normal, across);
        const float share = max(length(in_plane), 1e-5);
        const float tilt = (dot(in_plane, flat_along) >= 0.0 ? 1.0 : -1.0) *
                           acos(clamp(dot(in_plane, to_camera) / share, -1.0, 1.0));
        // Below these, the surface itself hides everything.
        const float low_ahead = cos(tilt + k_pi * 0.5);
        const float low_behind = cos(tilt - k_pi * 0.5);

        const float2 toward = float2(way.x, -way.y) * radius;
        const float ahead = horizon(uv, toward, step_noise, position, to_camera, low_ahead);
        const float behind = horizon(uv, -toward, step_noise, position, to_camera, low_behind);
        const float h0 = -acos(clamp(behind, -1.0, 1.0));
        const float h1 = acos(clamp(ahead, -1.0, 1.0));
        const float arc0 = (cos(tilt) + 2.0 * h0 * sin(tilt) - cos(2.0 * h0 - tilt)) * 0.25;
        const float arc1 = (cos(tilt) + 2.0 * h1 * sin(tilt) - cos(2.0 * h1 - tilt)) * 0.25;
        light += share * (arc0 + arc1);
    }
    light = pow(saturate(light / float(k_lines)), screen.occlusion.y);
    return float4(light, light, light, 1.0);
}
