#version 460
// deko3d backend (switch/rt_deko3d.c), fast path 0: clears (rr_fsh.glsl's mode 1).
layout (location = 0) out vec4 outColor;
struct Stage { ivec4 a; ivec4 b; ivec4 c; vec4 d; };
layout (std140, binding = 0) uniform State { vec4 tf; vec4 fogc; vec4 fogp; vec4 view; ivec4 f0; ivec4 f1; vec4 clr; Stage st[8]; } u;
void main() { outColor = u.clr; }
