#version 460
// deko3d backend (switch/rt_deko3d.c), fast path 1: texture 0 x vertex colour, optional vertex fog. Same result as rr_fsh.glsl for the states
// that fast_of() accepts. No discard, so the GPU can do the whole depth test before shading. Any edit needs a hardware run of switch/replay.
layout (location = 0) in vec4 vDif;
layout (location = 1) in vec4 vSpc;
layout (location = 2) in vec4 vUV;
layout (location = 0) out vec4 outColor;
struct Stage { ivec4 a; ivec4 b; ivec4 c; vec4 d; };
layout (std140, binding = 0) uniform State { vec4 tf; vec4 fogc; vec4 fogp; vec4 view; ivec4 f0; ivec4 f1; vec4 clr; Stage st[8]; } u;
layout (binding = 0) uniform sampler2D tex0;
void main()
{
    vec4 c = texture(tex0, vUV.xy, u.st[0].d.x) * vDif;
    float f = u.f0.z != 0 ? clamp(vSpc.a, 0.0, 1.0) : 1.0;
    outColor = vec4(f * c.rgb + (1.0 - f) * u.fogc.rgb, c.a);
}
