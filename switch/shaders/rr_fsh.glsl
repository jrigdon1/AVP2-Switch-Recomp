#version 460
// No colour key here: states that use one are drawn with rrc_fsh.glsl. The lookup that used to be in samp() (textureQueryLod,
// textureQueryLevels, textureSize, texelFetch) gave random wrong 4x8 pixel blocks on hardware (black/dark/bright spots), even
// when never executed; Eden never shows it. This exact text compiles to the shader that passed 10 identical runs on hardware
// (rrk_fsh, 2026-12-12); a tidied version without the unused colour-key arguments compiled to different code, so any edit here
// needs a new run of switch/replay on hardware.
// deko3d backend (switch/rt_deko3d.c), fragment stage: the Direct3D 7 texture stage cascade, specular add, fog,
// colour key and alpha test, written to match rt_swr.c's shade(). Blending and the depth test are fixed-function.
layout (location = 0) in vec4 vDif;
layout (location = 1) in vec4 vSpc;
layout (location = 2) in vec4 vUV;
layout (location = 0) out vec4 outColor;

// st[s].a: colorop ca1 ca2 alphaop; .b: aa1 aa2 tci has_tex; .c: has_ck addru addrv -; .d: lodbias
struct Stage { ivec4 a; ivec4 b; ivec4 c; vec4 d; };
layout (std140, binding = 0) uniform State {
    vec4 tf;
    vec4 fogc;
    vec4 fogp;      // fog start, end, density, z bias
    vec4 view;      // alpha ref, -, 1/width, 1/height
    ivec4 f0;       // stages, specular, fog, fog table mode
    ivec4 f1;       // alpha test, alpha func, colour key, mode (1: clear)
    vec4 clr;
    Stage st[8];
} u;

layout (binding = 0) uniform sampler2D tex0;
layout (binding = 1) uniform sampler2D tex1;
layout (binding = 2) uniform sampler2D tex2;
layout (binding = 3) uniform sampler2D tex3;

int fmodi(int i, int n) { float fi = float(i), fn = float(n); return int(fi - fn * floor(fi / fn)); }   // i mod n, >= 0 (exact for texel indices)
int wrapi(int i, int n, int mode)
{
    if (mode == 2) { int p = 2 * n; i = fmodi(i, p); return i < n ? i : p - 1 - i; }   // mirror
    if (mode == 3 || mode == 4) return clamp(i, 0, n - 1);                             // clamp, border
    return fmodi(i, n);                                                                // wrap
}
// the sample, and whether the nearest texel is a colour-keyed hole (decoded as ARGB 0)
vec4 samp(sampler2D t, vec2 uv, float bias, bool ck, int au, int av, inout bool keyed)
{
    vec4 c = texture(t, uv, bias);
    return c;
}
vec4 getarg(int sel, vec4 dif, vec4 cur, vec4 t, vec4 spc)
{
    int k = sel & 15;
    vec4 s = k == 0 ? dif : k == 2 ? t : k == 3 ? u.tf : k == 4 ? spc : cur;
    if ((sel & 16) != 0) s = 1.0 - s;
    if ((sel & 32) != 0) s = vec4(s.a);
    return s;
}
vec4 op(int o, vec4 a, vec4 b, float aa, vec4 dif, vec4 cur, vec4 t)
{
    switch (o) {
    case 2: return a;
    case 3: return b;
    case 4: return a * b;
    case 5: return clamp(2.0 * a * b, 0.0, 1.0);
    case 6: return clamp(4.0 * a * b, 0.0, 1.0);
    case 7: return clamp(a + b, 0.0, 1.0);
    case 8: return clamp(a + b - 0.5, 0.0, 1.0);
    case 9: return clamp(2.0 * (a + b - 0.5), 0.0, 1.0);
    case 10: return clamp(a - b, 0.0, 1.0);
    case 11: return clamp(a + b - a * b, 0.0, 1.0);
    case 12: return a * dif.a + b * (1.0 - dif.a);
    case 13: return a * t.a + b * (1.0 - t.a);
    case 14: return a * u.tf.a + b * (1.0 - u.tf.a);
    case 15: return clamp(a + b * (1.0 - t.a), 0.0, 1.0);
    case 16: return a * cur.a + b * (1.0 - cur.a);
    case 18: return clamp(a + aa * b, 0.0, 1.0);
    case 19: return clamp(a * b + aa, 0.0, 1.0);
    case 20: return clamp(a + (1.0 - aa) * b, 0.0, 1.0);
    case 21: return clamp((1.0 - a) * b + aa, 0.0, 1.0);
    default: return a * b;
    }
}
bool cmpf(int f, float a, float b)
{
    switch (f) { case 1: return false; case 2: return a < b; case 3: return a == b; case 4: return a <= b; case 5: return a > b; case 6: return a != b; case 7: return a >= b; default: return true; }
}

// one texture stage; called with a constant stage index and its own sampler (no dynamic sampler selection: simpler for the
// GPU, and Eden's shader recompiler crashed on the earlier loop + switch form)
void stage(int s, sampler2D tx, vec4 dif, vec4 spc, inout vec4 cur, inout bool keyed)
{
    ivec4 A = u.st[s].a, B = u.st[s].b, C = u.st[s].c;
    vec4 t = vec4(1.0);
    if (B.w != 0) t = samp(tx, B.z != 0 ? vUV.zw : vUV.xy, u.st[s].d.x, C.x != 0, C.y, C.z, keyed);
    vec4 a1 = getarg(A.y, dif, cur, t, spc), a2 = getarg(A.z, dif, cur, t, spc);
    vec4 r;
    r.rgb = op(A.x, a1, a2, a1.a, dif, cur, t).rgb;
    if (A.w != 1) {
        a1 = getarg(B.x, dif, cur, t, spc); a2 = getarg(B.y, dif, cur, t, spc);
        r.a = op(A.w, vec4(a1.a), vec4(a2.a), a1.a, dif, cur, t).a;
    } else r.a = cur.a;
    cur = r;
}

// the shaded colour; kill: the pixel is discarded (colour key, alpha test)
vec4 shade(out bool kill)
{
    kill = false;
    vec4 dif = vDif, spc = vSpc, cur = dif;
    bool keyed = false;
    if (u.f0.x > 0) stage(0, tex0, dif, spc, cur, keyed);   // stages beyond 4 are not drawn (rt_deko3d.c warns)
    if (u.f0.x > 1) stage(1, tex1, dif, spc, cur, keyed);
    if (u.f0.x > 2) stage(2, tex2, dif, spc, cur, keyed);
    if (u.f0.x > 3) stage(3, tex3, dif, spc, cur, keyed);
    if (keyed && u.f1.z != 0) kill = true;
    if (u.f0.y != 0) cur.rgb = clamp(cur.rgb + spc.rgb, 0.0, 1.0);
    if (u.f0.z != 0) {
        float f;
        if (u.f0.w != 0) {
            float w = gl_FragCoord.w > 1e-20 ? 1.0 / gl_FragCoord.w : 1e20;
            if (u.f0.w == 3) f = u.fogp.y > u.fogp.x ? (u.fogp.y - w) / (u.fogp.y - u.fogp.x) : 1.0;
            else if (u.f0.w == 1) f = exp(-u.fogp.z * w);
            else { float q = u.fogp.z * w; f = exp(-q * q); }
        } else f = spc.a;
        f = clamp(f, 0.0, 1.0);
        cur.rgb = f * cur.rgb + (1.0 - f) * u.fogc.rgb;
    }
    if (u.f1.x != 0 && !cmpf(u.f1.y, floor(cur.a * 255.0 + 0.5), u.view.x)) kill = true;
    return cur;
}
// no early return in main: Eden's shader recompiler crashed on one (a clear path returning before the shading)
void main()
{
    if (u.f1.w == 1) outColor = u.clr;
    else {
        bool kill;
        vec4 c = shade(kill);
        if (kill) discard;
        outColor = c;
    }
}
