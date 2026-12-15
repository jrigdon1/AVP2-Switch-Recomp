#version 460
// deko3d backend (switch/rt_deko3d.c), vertex stage: RrVtx in screen space (Direct3D 7 pixel centres at integers,
// z 0..1, rhw) -> clip space with w = 1/rhw so the attributes interpolate perspective-correctly, like rt_swr.c.
layout (location = 0) in vec4 inPos;      // x y z rhw
layout (location = 1) in vec4 inDif;      // diffuse r g b a
layout (location = 2) in vec4 inSpc;      // specular r g b, vertex fog
layout (location = 3) in vec4 inUV;       // stage 0 u v, stage 1 u v

layout (location = 0) out vec4 vDif;
layout (location = 1) out vec4 vSpc;
layout (location = 2) out vec4 vUV;

struct Stage { ivec4 a; ivec4 b; ivec4 c; vec4 d; };
layout (std140, binding = 0) uniform State {
    vec4 tf;        // TEXTUREFACTOR
    vec4 fogc;      // fog colour
    vec4 fogp;      // fog start, end, density, z bias
    vec4 view;      // alpha ref, -, 1/width, 1/height
    ivec4 f0;       // stages, specular, fog, fog table mode
    ivec4 f1;       // alpha test, alpha func, colour key, mode (1: clear)
    vec4 clr;       // clear colour
    Stage st[8];
} u;

void main()
{
    float w = 1.0 / max(inPos.w, 1e-20);
    vec2 ndc = (inPos.xy + 0.5) * u.view.zw * 2.0 - 1.0;
    ndc.y = -ndc.y;                 // deko3d (OriginUpperLeft): clip y +1 is the top row, as in Direct3D
    float z = inPos.z - u.fogp.w;
    gl_Position = vec4(ndc * w, z * w, w);
    vDif = inDif; vSpc = inSpc; vUV = inUV;
}
