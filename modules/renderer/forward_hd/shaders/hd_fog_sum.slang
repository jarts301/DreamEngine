// The fog's boxes added up from the camera out, for the 'forward_hd' renderer (ADR 0164): what
// hd_fog_light.slang left in each, dimmed by the fog in front of it. Each box then holds all the
// light the fog sends from up to its far end, and in w how much it hides, so that a surface reads
// its fog with two lookups.

#include "fog_volume.slang"
#include "fog_boxes.slang"

[shader("fragment")]
float4 fragment_main(VertexOutput input) : SV_Target {
    const float3 box = box_at(input.uv);
    const float reach = fog.forward.w;
    const float2 uv = (box.xy + 0.5) / k_fog_boxes;
    const float per_meter = length(ray_through(uv));
    const int slices = int(box.z + 0.5) + 1;
    float3 light = float3(0.0, 0.0, 0.0);
    float through = 1.0;
    float near = 0.0;
    for (int slice = 0; slice < slices; ++slice) {
        const float far = fog_slice_to_depth(float(slice + 1), reach);
        const float4 here = fog_slice(uv, float(slice));
        const float passed = exp(-here.a * (far - near) * per_meter);
        light += here.rgb * (through * (1.0 - passed));
        through *= passed;
        near = far;
    }
    return float4(light, 1.0 - through);
}
