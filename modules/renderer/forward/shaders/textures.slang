// How a surface's textures are read, in the passes that see them. Not a shader of its own. Included
// after `frame`.

#if defined(DREAM_FINER_TEXTURES)
// By as much finer as the finished picture has more pixels than the scene (ADR 0203).
#define DREAM_SAMPLE(texture, uv) texture.SampleBias(uv, frame.camera_position.w)
#else
#define DREAM_SAMPLE(texture, uv) texture.Sample(uv)
#endif
