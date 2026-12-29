// Two directions along a surface, square to its normal and each other, which decals' tilts of the
// normal are kept along (ADR 0165): the pass that draws decals and the one that lights the surface
// find the same two. They change smoothly with the normal, but for one that surfaces hardly ever
// have, so the two passes' rounding never turns them around. Not a shader of its own.
void decal_axes(float3 normal, out float3 across, out float3 along) {
    const float3 pole = float3(0.36, 0.48, 0.8);
    const float3 first = float3(0.8, -0.6, 0.0);
    const float3 second = float3(0.48, 0.64, -0.6);
    // The shortest turn that takes the pole to the normal, applied to the pole's own two.
    const float3 halfway = (normal + pole) / max(1.0 + dot(normal, pole), 1e-4);
    across = first - halfway * dot(normal, first);
    along = second - halfway * dot(normal, second);
}
