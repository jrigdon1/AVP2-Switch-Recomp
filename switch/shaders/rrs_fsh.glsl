#version 460
// debugging stand-in for rr_fsh.glsl: vertex colour only (selected by sdmc:/avp2/rrdump/simplefs in the replay app)
layout (location = 0) in vec4 vDif;
layout (location = 1) in vec4 vSpc;
layout (location = 2) in vec4 vUV;
layout (location = 0) out vec4 outColor;
void main() { outColor = vDif; }
