// The second pass of FidelityFX Super Resolution 1, RCAS: sharpens the enlarged picture, as much at
// each pixel as its neighbors allow without a color going past black or white, onto the window (ADR
// 0167).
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

// Sharpening more than this looks unnatural.
static const float k_limit = 0.25 - 1.0 / 16.0;

// The colors are encoded as sRGB has them, which the window's format does again.
float3 decoded(float3 color) {
    return select(color <= 0.04045, color / 12.92,
                  pow(max((color + 0.055) / 1.055, 1e-6), 2.4));
}

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    //     b
    //   d e f
    //     h
    const int2 at = int2(input.uv * constants.picture.xy);
    const float3 b = texel(at + int2(0, -1));
    const float3 d = texel(at + int2(-1, 0));
    const float3 e = texel(at);
    const float3 f = texel(at + int2(1, 0));
    const float3 h = texel(at + int2(0, 1));

    const float3 low = min(min(b, d), min(f, h));
    const float3 high = max(max(b, d), max(f, h));
    // How much of the neighbors can be taken away before the darkest color would go below 0, or
    // the brightest above 1.
    const float3 until_black = min(low, e) / max(4.0 * high, 1e-5);
    const float3 until_white = (1.0 - max(high, e)) / min(4.0 * low - 4.0, -1e-5);
    const float3 lobes = max(-until_black, until_white);
    const float lobe =
        max(-k_limit, min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * constants.picture.z;
    const float3 sharp = (lobe * (b + d + h + f) + e) / (4.0 * lobe + 1.0);
    return float4(decoded(saturate(sharp)), 1.0);
}
