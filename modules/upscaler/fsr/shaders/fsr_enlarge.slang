// The first pass of FidelityFX Super Resolution 1, EASU: makes a picture larger, from the 12 texels
// around each pixel, by a filter that is turned along the edge there and stretched with it, so edges
// stay thin and without steps (ADR 0167).
//
// From AMD's ffx_fsr1.h, written again for Slang, with fetches of single texels in place of
// gathers, and divisions in place of its approximations by bits:
//
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#include "fsr_screen.slang"

// Adds the direction of the brightness around one of the four nearest texels, c, and how much of an
// edge it is, by how near that texel is:
//     a
//   b c d
//     e
void add_direction(inout float2 direction, inout float edge, float weight, float a, float b,
                   float c, float d, float e) {
    // A slope that goes on, on both sides of c, is an edge, and one that turns back isn't.
    const float across = d - b;
    const float steepest_across = max(abs(d - c), abs(c - b));
    const float edge_across = saturate(abs(across) / max(steepest_across, 1e-5));
    const float down = e - a;
    const float steepest_down = max(abs(e - c), abs(c - a));
    const float edge_down = saturate(abs(down) / max(steepest_down, 1e-5));
    direction += float2(across, down) * weight;
    edge += (edge_across * edge_across + edge_down * edge_down) * weight;
}

struct Kernel {
    float2 direction;
    float2 stretch;
    // How far below zero it goes, and the squared distance at which it ends.
    float lobe;
    float end;
};

// Adds one texel, `offset` from the pixel, by a curve near Lanczos' with two lobes.
void add_texel(inout float3 sum, inout float weights, Kernel kernel, float2 offset, float3 color) {
    float2 v = float2(dot(offset, kernel.direction),
                      dot(offset, float2(-kernel.direction.y, kernel.direction.x)));
    v *= kernel.stretch;
    const float squared = min(dot(v, v), kernel.end);
    float base = 2.0 / 5.0 * squared - 1.0;
    float window = kernel.lobe * squared - 1.0;
    base *= base;
    window *= window;
    base = 25.0 / 16.0 * base - (25.0 / 16.0 - 1.0);
    const float weight = base * window;
    sum += color * weight;
    weights += weight;
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    // The texels are named as AMD names them, with the pixel between f, g, j and k:
    //     b c
    //   e f g h
    //   i j k l
    //     n o
    const float2 at = input.uv * constants.picture.xy - 0.5;
    const float2 corner = floor(at);
    const float2 p = at - corner;
    const int2 first = int2(corner);
    const float3 b = texel(first + int2(0, -1));
    const float3 c = texel(first + int2(1, -1));
    const float3 e = texel(first + int2(-1, 0));
    const float3 f = texel(first);
    const float3 g = texel(first + int2(1, 0));
    const float3 h = texel(first + int2(2, 0));
    const float3 i = texel(first + int2(-1, 1));
    const float3 j = texel(first + int2(0, 1));
    const float3 k = texel(first + int2(1, 1));
    const float3 l = texel(first + int2(2, 1));
    const float3 n = texel(first + int2(0, 2));
    const float3 o = texel(first + int2(1, 2));

    const float bl = brightness(b);
    const float cl = brightness(c);
    const float el = brightness(e);
    const float fl = brightness(f);
    const float gl = brightness(g);
    const float hl = brightness(h);
    const float il = brightness(i);
    const float jl = brightness(j);
    const float kl = brightness(k);
    const float ll = brightness(l);
    const float nl = brightness(n);
    const float ol = brightness(o);

    float2 direction = float2(0.0, 0.0);
    float edge = 0.0;
    add_direction(direction, edge, (1.0 - p.x) * (1.0 - p.y), bl, el, fl, gl, jl);
    add_direction(direction, edge, p.x * (1.0 - p.y), cl, fl, gl, hl, kl);
    add_direction(direction, edge, (1.0 - p.x) * p.y, fl, il, jl, kl, nl);
    add_direction(direction, edge, p.x * p.y, gl, jl, kl, ll, ol);

    const float squared = dot(direction, direction);
    direction = squared < 1.0 / 32768.0 ? float2(1.0, 0.0) : direction / sqrt(max(squared, 1e-9));
    edge *= 0.5;
    edge *= edge;

    Kernel kernel;
    kernel.direction = direction;
    // Longer along edges that aren't upright or level, by up to the square root of 2, and up to
    // twice as long along an edge as across it.
    const float diagonal = 1.0 / max(abs(direction.x), abs(direction.y));
    kernel.stretch = float2(1.0 + (diagonal - 1.0) * edge, 1.0 - 0.5 * edge);
    kernel.lobe = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * edge;
    kernel.end = 1.0 / kernel.lobe;

    float3 sum = float3(0.0, 0.0, 0.0);
    float weights = 0.0;
    add_texel(sum, weights, kernel, float2(0.0, -1.0) - p, b);
    add_texel(sum, weights, kernel, float2(1.0, -1.0) - p, c);
    add_texel(sum, weights, kernel, float2(-1.0, 1.0) - p, i);
    add_texel(sum, weights, kernel, float2(0.0, 1.0) - p, j);
    add_texel(sum, weights, kernel, float2(0.0, 0.0) - p, f);
    add_texel(sum, weights, kernel, float2(-1.0, 0.0) - p, e);
    add_texel(sum, weights, kernel, float2(1.0, 1.0) - p, k);
    add_texel(sum, weights, kernel, float2(2.0, 1.0) - p, l);
    add_texel(sum, weights, kernel, float2(2.0, 0.0) - p, h);
    add_texel(sum, weights, kernel, float2(1.0, 0.0) - p, g);
    add_texel(sum, weights, kernel, float2(1.0, 2.0) - p, o);
    add_texel(sum, weights, kernel, float2(0.0, 2.0) - p, n);

    // Never past the four nearest texels, so there are no halos.
    const float3 low = min(min(f, g), min(j, k));
    const float3 high = max(max(f, g), max(j, k));
    return float4(min(high, max(low, sum / weights)), 1.0);
}
