// The fog that lights shine into, for the 'forward_hd' renderer (ADR 0164): the view cut into boxes,
// 160 across, 90 down and 64 deep, kept in one flat texture as 8 rows of 8 slices. Slices are
// thinner near the camera. Not a shader of its own.

#if !defined(DREAM_FOG_VOLUME)
#define DREAM_FOG_VOLUME 1

static const float2 k_fog_boxes = float2(160.0, 90.0);
static const float k_fog_slices = 64.0;
static const uint k_fog_slices_across = 8;

// The slices, filtered and clamped to the texture's edges. Texture slot 12.
[[vk::binding(18, 0)]]
Sampler2D fog_boxes : register(t16) : register(s12);

// One slice at a place on screen, blended between its boxes.
float4 fog_slice(float2 uv, float slice) {
    const uint index = uint(slice + 0.5);
    const float2 corner =
        float2(float(index % k_fog_slices_across), float(index / k_fog_slices_across));
    // Kept half a box inside, where the slices beside it don't show.
    const float2 inside = clamp(uv * k_fog_boxes, 0.5, k_fog_boxes - 0.5);
    return fog_boxes.SampleLevel((corner * k_fog_boxes + inside) /
                                     (k_fog_boxes * float(k_fog_slices_across)),
                                 0.0);
}

// How deep into the slices a distance along the view is, from 0 to k_fog_slices at `reach` meters.
float fog_depth_to_slice(float depth, float reach) {
    return sqrt(saturate(depth / reach)) * k_fog_slices;
}

float fog_slice_to_depth(float slice, float reach) {
    const float share = slice / k_fog_slices;
    return share * share * reach;
}

// From the slices added up: the light the fog sends from up to `depth` meters along the view, and in
// w, how much it hides.
float4 fog_up_to(float2 uv, float depth, float reach) {
    // Each slice holds the sum up to its far end.
    const float at = fog_depth_to_slice(depth, reach) - 1.0;
    const float low = floor(at);
    const float4 far = fog_slice(uv, min(low + 1.0, k_fog_slices - 1.0));
    const float4 near = low < 0.0 ? float4(0.0, 0.0, 0.0, 0.0) : fog_slice(uv, low);
    return lerp(near, far, at - low);
}

#endif
