// What hd_water.slang and hd_water_fog.slang draw, after forward.slang's lights, shadows, rooms and
// fog. Not a shader of its own. The scene without water was copied just before, with how far away
// each pixel is in its opacity: the bottom is looked up there, moved by the waves, and so is what
// the surface mirrors.

struct WaterUniforms {
    // xyz: its middle. w: 1 for an ellipse.
    float4 middle;
    // xy: its own X axis, along the world's X and Z; its Z axis is that turned by a quarter.
    // zw: how far it goes along both.
    float4 axis;
    // rgb: its color where it is deep. w: its clarity, in meters.
    float4 color;
    // Roughness, refraction, foam's depth, and how strong ripples are.
    float4 surface;
    // How far two layers of ripples have drifted, in meters along X and Z.
    float4 drift;
    // xyz: the camera's forward direction. w: how far to look for what is mirrored, or 0.
    float4 forward;
    // xy: the scene's size, in pixels. z: the frame's place in the noise's cycle.
    float4 screen;
    // A wave's turn is x * world.x + y * world.z + z, and w is how high its crests are.
    float4 waves[8];
};

[[vk::binding(8, 0)]]
ConstantBuffer<WaterUniforms> water : register(b2);

// The grid's cells from its middle to its edge, as forward_renderer.cpp makes it.
static const float k_half_cells = 64.0;
// Where cells are at most this wide, in meters: around the camera.
static const float k_near_cell = 0.15;

// The waves' height at a place, and its slope along X and Z, of waves long enough for steps of
// `step` meters to show. `lost` is how much slope the others would have had, squared.
float3 waves_at(float2 place, float step, out float lost) {
    float3 sum = float3(0.0, 0.0, 0.0);
    lost = 0.0;
    for (int index = 0; index < 8; ++index) {
        const float4 wave = water.waves[index];
        if (wave.w <= 0.0) {
            continue;
        }
        const float steps = length(wave.xy);
        const float kept = saturate(2.0 * k_pi / (steps * max(step, 1e-5)) * 0.5 - 1.0);
        const float angle = dot(wave.xy, place) + wave.z;
        const float steep = steps * wave.w;
        // Sharper crests than troughs, as water::spot_at has them.
        sum.x += kept * wave.w * (cos(angle) + 0.5 * steep * cos(2.0 * angle));
        sum.yz += wave.xy * (-kept * wave.w * (sin(angle) + steep * sin(2.0 * angle)));
        lost += (1.0 - kept) * steep * steep * 0.5;
    }
    return sum;
}

// A number from 0 to 1 for each square of a grid that repeats every 1024.
float square_number(int2 square) {
    uint n = uint(square.x & 1023) + uint(square.y & 1023) * 1024u;
    n = (n ^ 61u) ^ (n >> 16u);
    n *= 9u;
    n = n ^ (n >> 4u);
    n *= 0x27d4eb2du;
    n = n ^ (n >> 15u);
    // No more than a half holds, which OpenGL ES makes of it.
    return float((n >> 8u) & 1023u) / 1023.0;
}

// Smooth noise from 0 to 1 in x, and its slope in y and z.
float3 noise_at(float2 place) {
    const int2 square = int2(floor(place));
    const float2 f = place - floor(place);
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    const float2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    const float a = square_number(square);
    const float b = square_number(square + int2(1, 0));
    const float c = square_number(square + int2(0, 1));
    const float d = square_number(square + int2(1, 1));
    const float across = a - b - c + d;
    return float3(a + (b - a) * u.x + (c - a) * u.y + across * u.x * u.y,
                  du * (float2(b - a, c - a) + across * u.yx));
}

struct WaterVertexInput {
    [[vk::location(0)]] float3 position : POSITION;
};

struct WaterVertexOutput {
    float4 position : SV_Position;
    float3 world_position : POSITION;
    // From -1 to 1 over its size.
    float2 place : TEXCOORD0;
};

// Where the grid's line at `t`, from -1 to 1, lies: closer together around the camera, at `eye`.
// The second is how wide the cells are there.
float2 warped(float t, float eye, float size) {
    const float middle = clamp(eye, -size, size);
    const float room = t < 0.0 ? size + middle : size - middle;
    const float even = min(k_near_cell * k_half_cells / max(room, 1e-3), 1.0);
    const float square = t * t;
    return float2(middle + room * t * (even + (1.0 - even) * square),
                  room * (even + 3.0 * (1.0 - even) * square) / k_half_cells);
}

[shader("vertex")]
WaterVertexOutput vertex_main(WaterVertexInput input) {
    const float2 across = water.axis.xy;
    const float2 along = float2(-across.y, across.x);
    const float2 off = frame.camera_position.xz - water.middle.xz;
    const float2 x = warped(input.position.x, dot(off, across), water.axis.z);
    const float2 z = warped(input.position.z, dot(off, along), water.axis.w);
    const float2 level = water.middle.xz + across * x.x + along * z.x;
    float lost;
    const float height = waves_at(level, max(x.y, z.y), lost).x;

    WaterVertexOutput output;
    output.world_position = float3(level.x, water.middle.y + height, level.y);
    output.position = mul(frame.view_projection, float4(output.world_position, 1.0));
    output.place = float2(x.x, z.x) / water.axis.zw;
    return output;
}

// Where a place is on the screen, and how far along the camera's view.
float3 on_screen(float3 place) {
    const float4 clip = mul(frame.view_projection, float4(place, 1.0));
    const float w = max(clip.w, 1e-4);
    return float3(clip.x / w * 0.5 + 0.5, 0.5 - clip.y / w * 0.5, clip.w);
}

// The scene without water at a place on the screen, from the nearest pixel.
float4 scene_at(float2 uv) {
    const float2 inside = clamp(floor(uv * water.screen.xy), 0.0, water.screen.xy - 1.0);
    return base_color_texture.SampleLevel((inside + 0.5) / water.screen.xy, 0.0);
}

// What the scene shows of what the water mirrors, and how sure that is, as screen_reflections.slang
// does for other surfaces in the last frame's picture.
float4 mirrored_scene(float3 start, float3 way, float2 pixel) {
    const float4 nothing = float4(0.0, 0.0, 0.0, 0.0);
    if (water.forward.w <= 0.0) {
        return nothing;
    }
    const float noise =
        frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))) + water.screen.z);
    const int steps = 32;
    float before = 0.0;
    for (int step = 0; step < steps; ++step) {
        const float share = (float(step) + 0.3 + 0.7 * noise) / float(steps);
        const float now = water.forward.w * share * share;
        const float3 there = on_screen(start + way * now);
        if (there.z <= 0.05 || any(there.xy <= 0.0) || any(there.xy >= 1.0)) {
            return nothing;
        }
        const float behind = there.z - scene_at(there.xy).a;
        if (behind > 0.0 && behind < 0.1 + (now - before) * 1.5) {
            float near_by = before;
            float far_off = now;
            float3 met = there;
            for (int halving = 0; halving < 5; ++halving) {
                const float between = (near_by + far_off) * 0.5;
                const float3 at = on_screen(start + way * between);
                if (at.z > scene_at(at.xy).a) {
                    far_off = between;
                    met = at;
                } else {
                    near_by = between;
                }
            }
            const float4 seen = scene_at(met.xy);
            const float2 edge = saturate(min(met.xy, 1.0 - met.xy) * 10.0);
            const float sure = edge.x * edge.y * saturate((1.0 - share) * 5.0) *
                               saturate(2.0 - abs(met.z - seen.a) / 0.3);
            return float4(clamp(seen.rgb, 0.0, 100.0), sure);
        }
        before = now;
    }
    return nothing;
}

[shader("fragment")]
float4 fragment_main(WaterVertexOutput input) : SV_Target {
    if (water.middle.w > 0.5 && dot(input.place, input.place) > 1.0) {
        discard;
    }
    const float3 position = input.world_position;
    const float3 from_eye = position - frame.camera_position.xyz;
    const float away = max(length(from_eye), 1e-4);
    const float3 look = from_eye / away;
    const float3 to_camera = -look;
    const bool under = to_camera.y < 0.0;

    // The surface's slope here. What is finer than a pixel makes it rougher instead.
    const float pixel = max(length(ddx(position.xz)), length(ddy(position.xz)));
    float lost;
    float2 slope = waves_at(position.xz, pixel, lost).yz;
    if (water.surface.w > 0.0) {
        const float coarse = saturate(1.0 / max(pixel, 1e-4) * 0.25 - 1.0);
        const float fine = saturate(1.0 / max(pixel, 1e-4) * 0.125 - 1.0);
        slope += water.surface.w *
                 (noise_at((position.xz - water.drift.xy) * 2.0).yz * coarse +
                  noise_at((position.xz - water.drift.zw) * 4.0).yz * (0.6 * fine));
        lost += water.surface.w * water.surface.w * ((1.0 - coarse) + 0.36 * (1.0 - fine)) * 0.3;
    }
    const float3 geometric = float3(0.0, under ? -1.0 : 1.0, 0.0);
    float3 normal = normalize(float3(-slope.x, 1.0, -slope.y));
    normal = under ? -normal : normal;
    // A wave's far side, seen through its near one, would face away.
    const float facing = dot(normal, to_camera);
    if (facing < 0.02) {
        normal = normalize(normal + to_camera * (0.02 - facing));
    }
    const float roughness = clamp(sqrt(water.surface.x * water.surface.x + sqrt(lost) * 0.25), 0.03, 1.0);
    // As narrow as the sun's highlight may be without sparkling away.
    const float alpha = max(roughness * roughness, 0.002);
    const float n_dot_v = max(dot(normal, to_camera), 1e-4);

    // What is under it: straight through, then moved by the slope, the more the deeper it is.
    const float slant = max(dot(look, water.forward.xyz), 0.05);
    const float2 uv = input.position.xy / water.screen.xy;
    const float surface_depth = away * slant;
    float4 below = scene_at(uv);
    const float straight = max(below.a - surface_depth, 0.0) / slant;
    const float bend = water.surface.y * 0.6 * min(straight, 2.0);
    const float3 bent = position + look * min(straight, 2.0) -
                        float3(normal.x, 0.0, normal.z) * bend;
    const float2 moved = on_screen(bent).xy;
    const float4 aside = scene_at(moved);
    // Not what stands before the water.
    if (all(moved > 0.0) && all(moved < 1.0) && aside.a > surface_depth) {
        below = aside;
    }
    const float through = under ? 0.0 : max(below.a - surface_depth, 0.0) / slant;
    // Its own color is what it takes away least of.
    const float most = max(water.color.r, max(water.color.g, water.color.b));
    float3 taken = 1.5 - water.color.rgb / max(most, 1e-4);
    taken *= 3.0 / (taken.r + taken.g + taken.b);
    const float3 passes = exp(-taken * (through / water.color.w));

    // The light that reaches it.
    const float3 to_light = frame.direction_to_light.xyz;
    const float3 light = frame.light_color_and_ambient.rgb;
    const float ambient = frame.light_color_and_ambient.a;
    const float sun = to_light.y > 0.0
                          ? sunlight(position, float3(0.0, 1.0, 0.0), input.position.xy)
                          : 0.0;
    const half3 f0 = half3(half(0.02));
    const float3 way = reflect(look, normal);
    // Down into the water, it would mirror what is under it.
    const float3 reflected = normalize(float3(way.x, under ? min(way.y, -0.01) : max(way.y, 0.01), way.z));
    float3 received = float3(ambient, ambient, ambient);
    float3 mirrored = received;
    if (frame.environment.x > 0.0) {
        const float2 turn = frame.environment.zw;
        const float last = frame.environment.y;
        // A little aside, as straight up has no way around, which some compilers warn about.
        received = environment_light(geometric + float3(0.0, 0.0, 0.001), turn, last) *
                   frame.environment.x;
        mirrored = environment_light(reflected, turn, roughness * (last - 1.0)) *
                   frame.environment.x;
    }
    const RoomLight room = room_light(position, geometric, normal, reflected, roughness);
    received = received * (1.0 - room.matte_share) + room.matte;
    mirrored = mirrored * (1.0 - room.mirrored_share) + room.mirrored;
    const float4 shown = mirrored_scene(position + geometric * 0.02, reflected, input.position.xy);
    mirrored = lerp(mirrored, shown.rgb, shown.a);

    half3 matte = half3(half(0.0));
    half3 shine = half3(half(0.0));
    if (sun > 0.0) {
        const float n_dot_l = saturate(dot(normal, to_light));
        if (n_dot_l > 0.0) {
            const float3 halfway = normalize(to_light + to_camera);
            const half3 f = fresnel(f0, half(saturate(dot(to_light, halfway))));
            const float brdf = distribution(saturate(dot(normal, halfway)), alpha) *
                               visibility(n_dot_v, n_dot_l, alpha) * k_pi;
            shine = relaxed(brdf * n_dot_l * sun * light * float3(f));
        }
    }
    // Lamps, on a white matte surface: what the water and its foam then give back of it.
    add_lights(position, half3(normal), geometric, half3(to_camera), half(n_dot_v), f0,
               half3(half(1.0)), alpha, matte, shine);
    const float3 lit = received + light * (sun * max(to_light.y, 0.0)) + float3(matte);

    const float mirrors = float(fresnel(f0, half(saturate(n_dot_v))).r);
    float3 inside = below.rgb * passes + water.color.rgb * lit * (1.0 - passes);

    // Foam where it is shallow: a rim at the shore, broken up farther out.
    float foam = 0.0;
    if (water.surface.z > 0.0 && !under) {
        const float deep = max(position.y - (position.y + look.y * through), 0.0);
        const float shallow = saturate(1.0 - deep / water.surface.z);
        const float broken = noise_at((position.xz - water.drift.xy * 0.5) * 4.0).x * 0.6 +
                             noise_at((position.xz + water.drift.zw * 0.5) * 8.0).x * 0.4;
        foam = smoothstep(0.0, 0.25, shallow * 1.1 - broken) * 0.85;
    }
    inside = lerp(inside, lit * 0.75, foam);
    const float share = mirrors * (1.0 - foam);
    float3 color = inside * (1.0 - share) + mirrored * share + float3(shine) * (1.0 - foam);

#if defined(DREAM_FOG)
    // What is seen through it has the fog before it already.
    const float own = 1.0 - (passes.r + passes.g + passes.b) / 3.0 * (1.0 - share) * (1.0 - foam);
    color = fogged(relaxed(color), own, fog_before(position));
#endif
    // Nothing shows where it ends against the shore.
    const float edge = under ? 1.0 : saturate(straight / 0.06);
    color = lerp(scene_at(uv).rgb, color, edge);
    return float4(color, 1.0);
}
