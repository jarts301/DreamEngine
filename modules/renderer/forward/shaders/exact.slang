// For forward_hd's two passes over the same triangles (ADR 0163): the lit pass draws only where it
// finds the depth that the first pass left, but for a few of the smallest steps. Close to the camera
// and far from the world's middle, rounding alone is more than that, so both must round alike:
// EXACT marks what a position comes from, for the compilers that read it from the code, and the
// build tells slangc the same for the others (_dream_shader_command). Without it, a graphics
// card's driver may shorten the sums differently in each pass, and triangles vanish.
#define EXACT precise

// The same as mul(from_world, place), written out: the driver may also shorten a matrix's product.
float4 exact_position(float4x4 from_world, float4 place) {
    EXACT float4 x = float4(from_world[0].x, from_world[1].x, from_world[2].x, from_world[3].x);
    EXACT float4 y = float4(from_world[0].y, from_world[1].y, from_world[2].y, from_world[3].y);
    EXACT float4 z = float4(from_world[0].z, from_world[1].z, from_world[2].z, from_world[3].z);
    EXACT float4 w = float4(from_world[0].w, from_world[1].w, from_world[2].w, from_world[3].w);
    EXACT float4 position = x * place.x + y * place.y + z * place.z + w * place.w;
    return position;
}
