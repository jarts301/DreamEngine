// Comes before a game's material shader, whose Parameters use it (ADR 0143): the value a parameter
// has until a material file or the game gives it one. The build reads it from the compiler, so it
// costs the shader nothing.
[__AttributeUsage(_AttributeTargets.Var)]
struct DefaultAttribute {
    float x;
    float y = 0.0;
    float z = 0.0;
    float w = 0.0;
};
