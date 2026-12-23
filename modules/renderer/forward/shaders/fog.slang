// The scene's fog (ADR 0145), for the _fog files' shaders, included after `frame` where DREAM_FOG is
// defined: scenes without fog are drawn without this code, which slows every pixel on phones. It is
// in the columns of the frame block's light_view_projection, which only the shadow passes need as a
// matrix. The block keeps that one declaration, as OpenGL links no shaders that declare it differently.

float4 fog_column(int index) {
    const float4x4 columns = frame.light_view_projection;
    return float4(columns[0][index], columns[1][index], columns[2][index], columns[3][index]);
}

// rgb: its color. w: the most it covers, 0 without fog.
float4 fog_color() {
    return fog_column(0);
}

// x: how dense it is at the camera's height. y: how far from the camera it starts. z: how fast it
// thins with height.
float4 fog_shape() {
    return fog_column(1);
}

// rgb: what is added toward the sun.
float4 fog_sun() {
    return fog_column(2);
}

// x: how far away the sky counts as. y: how much of the fog covers the sky overhead.
float4 fog_sky() {
    return fog_column(3);
}

// How much of what is `along` from the camera the fog hides.
float fog_amount(float3 along) {
    // The fog's density changes with height as exp(-height), so its mean on the way there is that of
    // exp(-x t) for t from 0 to 1.
    const float x = clamp(along.y * fog_shape().z, -60.0, 60.0);
    const float mean = abs(x) > 0.01 ? (1.0 - exp(-x)) / x : 1.0 - 0.5 * x;
    const float path = max(length(along) - fog_shape().y, 0.0);
    return (1.0 - exp(-path * fog_shape().x * mean)) * fog_color().w;
}

// The fog's color in a direction from the camera, with length 1.
float3 fog_light(float3 direction) {
    float toward_sun = saturate(dot(direction, frame.direction_to_light.xyz));
    toward_sun *= toward_sun;
    toward_sun *= toward_sun;
    return fog_color().rgb + fog_sun().rgb * (toward_sun * toward_sun);
}

// The fog in front of a point in the world: its color, and in w how much of the point it hides.
float4 fog_before(float3 world_position) {
    const float3 along = world_position - frame.camera_position.xyz;
    return float4(fog_light(along / max(length(along), 1e-4)), fog_amount(along));
}

// A color premultiplied by its coverage, behind that fog. What a surface lets through has the fog
// already, so it only gets its own share.
float3 fogged(half3 color, float coverage, float4 fog) {
    const half hidden = half(fog.w);
    return float3(color * (half(1.0) - hidden) + half3(fog.rgb) * (hidden * half(coverage)));
}
