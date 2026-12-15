// Unit test for the fake DirectDraw 7 / Direct3D 7 (runtime/rt_ddraw.c) and its rasterizer (runtime/rt_raster.c).
// Calls the COM methods through their guest vtables like the lifted d3d.ren does (stdcall, checks the pops), and
// checks pixels the rasterizer wrote.
// Build (MSYS2): gcc -std=gnu11 -O1 -w -Iruntime -o unit_ddraw tests/imports/unit_ddraw.c runtime/rt.c runtime/rt_env.c
//                runtime/rt_imports.c runtime/rt_bind.c runtime/rt_files.c runtime/rt_win.c runtime/rt_dinput.c runtime/rt_render.c
//                runtime/rt_hostwin.c runtime/rt_thread.c runtime/rt_ddraw.c runtime/rt_raster.c -lm -lgdi32 -luser32
// Run:           ./unit_ddraw <any dir>
#include "rt_ddraw.h"
#include "rt_host.h"
#include <stdarg.h>

/* fake guest callbacks (stdcall): they record what they were given */
static char g_dd_name[64]; static int g_ndd;
static uint32_t g_modes[64][3]; static int g_nmodes;
static uint32_t g_pf[16][3]; static int g_npf;
static uint32_t g_attached; static int g_natt;
static void cb_dd(CPU* c) { snprintf(g_dd_name, 64, "%s", (char*)g_mem + IARG(c, 2)); g_ndd++; c->r[0] = 1; c->r[4] += 20; }
static void cb_mode(CPU* c) { uint32_t d = IARG(c, 0); if (g_nmodes < 64) { g_modes[g_nmodes][0] = LD32(d + 12); g_modes[g_nmodes][1] = LD32(d + 8); g_modes[g_nmodes][2] = LD32(d + 72 + 12); g_nmodes++; } c->r[0] = 1; c->r[4] += 12; }
static void cb_pf(CPU* c) { uint32_t p = IARG(c, 0); if (g_npf < 16) { g_pf[g_npf][0] = LD32(p + 4); g_pf[g_npf][1] = LD32(p + 12); g_pf[g_npf][2] = LD32(p + 28); g_npf++; } c->r[0] = 1; c->r[4] += 12; }
static void cb_att(CPU* c) { g_attached = IARG(c, 0); g_natt++; c->r[0] = 0; c->r[4] += 16; }
const RtFunc rt_funcs[] = { { 0x401000u, cb_dd }, { 0x401100u, cb_mode }, { 0x401200u, cb_pf }, { 0x401300u, cb_att } };
const uint32_t rt_nfuncs = 4;
const RtFuncName rt_func_names[] = { { 0x401000u, "cb_dd" } };
const uint32_t rt_nfunc_names = 1;
const RtImport rt_imports[] = { { 0, "x", "x" } };
const uint32_t rt_nimports = 0;

static CPU cpu;
static int bad;
static void check(const char* what, int ok) { printf("  %-60s %s\n", what, ok ? "ok" : "FAIL"); bad += !ok; }
static uint32_t com(uint32_t obj, uint32_t idx, int n, ...)
{
    va_list ap; va_start(ap, n);
    uint32_t esp = cpu.r[4];
    cpu.r[4] -= 8u + 4u * (uint32_t)n;
    ST32(cpu.r[4], 0xdeadbeefu); ST32(cpu.r[4] + 4, obj);
    for (int i = 0; i < n; ++i) ST32(cpu.r[4] + 8u + 4u * (uint32_t)i, va_arg(ap, uint32_t));
    va_end(ap);
    rt_call(&cpu, LD32(LD32(obj) + 4u * idx));
    if (cpu.r[4] != esp) { printf("  FAIL method %u pops wrong size\n", idx); ++bad; }
    cpu.r[4] = esp;
    return cpu.r[0];
}
static uint32_t api(const char* name, int n, ...)
{
    RtImpFn fn = 0; uint32_t pop = 0;
    for (uint32_t i = 0; i < rt_nimpls_ddraw; ++i) if (!strcmp(rt_impls_ddraw[i].name, name)) { fn = rt_impls_ddraw[i].fn; pop = rt_impls_ddraw[i].pop; }
    if (!fn) { printf("  FAIL no %s\n", name); ++bad; return 0xffffffffu; }
    if (pop != 4u * (uint32_t)n) { printf("  FAIL %s pops %u\n", name, pop); ++bad; }
    va_list ap; va_start(ap, n);
    uint32_t esp = cpu.r[4];
    cpu.r[4] -= 4u + 4u * (uint32_t)n; ST32(cpu.r[4], 0xdeadbeefu);
    for (int i = 0; i < n; ++i) ST32(cpu.r[4] + 4u + 4u * (uint32_t)i, va_arg(ap, uint32_t));
    va_end(ap);
    uint32_t r = fn(&cpu); cpu.r[4] = esp; return r;
}
static uint32_t guid(uint32_t d1, uint16_t d2, uint16_t d3, const char* d4hex)
{
    uint32_t a = rt_malloc(16); ST32(a, d1); ST16(a + 4, d2); ST16(a + 6, d3);
    for (int i = 0; i < 8; ++i) { unsigned x; sscanf(d4hex + 2 * i, "%2x", &x); ST8(a + 8 + (uint32_t)i, x); }
    return a;
}
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
/* DDSURFACEDESC2 */
static uint32_t g_sd;
static uint32_t sd(uint32_t flags, uint32_t w, uint32_t h, uint32_t caps)
{
    memset(g_mem + g_sd, 0, 124); ST32(g_sd, 124); ST32(g_sd + 4, flags); ST32(g_sd + 8, h); ST32(g_sd + 12, w); ST32(g_sd + 104, caps);
    return g_sd;
}
static void sd_pf(uint32_t fl, uint32_t bits, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    uint32_t p = g_sd + 72; ST32(p, 32); ST32(p + 4, fl); ST32(p + 12, bits); ST32(p + 16, r); ST32(p + 20, g); ST32(p + 24, b); ST32(p + 28, a);
}
enum { DD_QI, DD_CREATESURFACE = 6, DD_ENUMMODES = 8, DD_GETCAPS = 11, DD_SETCOOP = 20, DD_SETMODE = 21 };
enum { S_RELEASE = 2, S_ADDATT = 3, S_BLT = 5, S_BLTFAST = 7, S_ENUMATT = 9, S_FLIP = 11, S_GETATT = 12, S_GETDESC = 22, S_LOCK = 25, S_SETCK = 29, S_UNLOCK = 32 };
enum { T_CREATEDEVICE = 4, T_CREATEVB = 5, T_ENUMZ = 6 };
enum { V_ENUMTEX = 4, V_CLEAR = 10, V_SETTRANSFORM = 11, V_SETVIEWPORT = 13, V_SETRS = 20, V_DRAW = 25, V_DRAWIDX = 26, V_DRAWVB = 31, V_SETTEX = 35, V_SETTSS = 37 };
enum { VB_LOCK = 3 };

static uint32_t g_target_mem, g_pitch;
static uint32_t px(int x, int y) { rr_flush(); return LD32(g_target_mem + (uint32_t)y * g_pitch + 4u * (uint32_t)x) & 0xFFFFFFu; }
static uint32_t g_vb;
/* TL vertex 0x1C4: x y z rhw diffuse specular u v */
static void tlv(int i, float x, float y, float z, uint32_t dif, uint32_t spec, float u, float v)
{
    uint32_t p = g_vb + 32u * (uint32_t)i; float f[4] = { x, y, z, 1.f };
    memcpy(g_mem + p, f, 16); ST32(p + 16, dif); ST32(p + 20, spec); memcpy(g_mem + p + 24, &u, 4); memcpy(g_mem + p + 28, &v, 4);
}
static void quad(uint32_t dev, float x0, float y0, float x1, float y1, float z, uint32_t dif, uint32_t spec)
{
    tlv(0, x0, y0, z, dif, spec, 0, 0); tlv(1, x1, y0, z, dif, spec, 1, 0); tlv(2, x1, y1, z, dif, spec, 1, 1); tlv(3, x0, y1, z, dif, spec, 0, 1);
    com(dev, V_DRAW, 5, 6u, 0x1C4u, g_vb, 4u, 0u);                    /* D3DPT_TRIANGLEFAN */
}

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    putenv("AVP2_HEADLESS=1"); setvbuf(stdout, NULL, _IONBF, 0);
    rt_set_game_root(argv[1]);
    if (rt_env_init()) return 1;
    rt_cpu_init(&cpu); rt_thread_init(&cpu);
    rt_bind_imports();
    uint32_t pp = rt_malloc(4), buf = rt_malloc(4096); g_sd = rt_malloc(128); g_vb = rt_malloc(32 * 64);
    uint32_t gDD7 = guid(0x15e65ec0u, 0x3b9c, 0x11d2, "b92f00609797ea5b"), gD3D7 = guid(0xf5049e77u, 0x4861, 0x11d2, "a40700a0c90629a8");
    uint32_t gHAL = guid(0x84E63dE0u, 0x46AA, 0x11CF, "816F0000C020156E");

    printf("DirectDraw:\n");
    check("DirectDrawEnumerateA -> one device \"display\"", api("DirectDrawEnumerateA", 2, 0x401000u, 0u) == 0 && g_ndd == 1 && !strcmp(g_dd_name, "display"));
    check("DirectDrawCreateEx(IID_IDirectDraw7)", api("DirectDrawCreateEx", 4, 0u, pp, gDD7, 0u) == 0 && LD32(pp));
    uint32_t dd = LD32(pp);
    memset(g_mem + buf, 0, 1024); ST32(buf, 380); ST32(buf + 512, 380);
    check("GetCaps: 3D, wide surfaces", com(dd, DD_GETCAPS, 2, buf, buf + 512) == 0 && (LD32(buf + 4) & 1u) && ((LD32(buf + 8) >> 12) & 1u));
    check("EnumDisplayModes: 640x480x32 and 1280x960x16 listed", com(dd, DD_ENUMMODES, 4, 0u, 0u, 0u, 0x401100u) == 0 && g_nmodes >= 14);
    { int a = 0, b = 0; for (int i = 0; i < g_nmodes; ++i) { if (g_modes[i][0] == 640 && g_modes[i][1] == 480 && g_modes[i][2] == 32) a = 1; if (g_modes[i][0] == 1280 && g_modes[i][1] == 960 && g_modes[i][2] == 16) b = 1; } check("  (both found)", a && b); }
    check("SetCooperativeLevel, SetDisplayMode 64x48x32", com(dd, DD_SETCOOP, 2, 0x1234u, 0x11u) == 0 && com(dd, DD_SETMODE, 5, 64u, 48u, 32u, 0u, 0u) == 0);
    check("QueryInterface(IID_IDirect3D7)", com(dd, DD_QI, 2, gD3D7, pp) == 0 && LD32(pp) && LD32(pp) != dd);
    uint32_t d3d = LD32(pp);

    /* fullscreen flip chain */
    check("CreateSurface primary + 1 back buffer", com(dd, DD_CREATESURFACE, 3, sd(0x21u, 0, 0, 0x200u | 0x10u | 0x8u | 0x2000u), pp, 0u) == 0);
    ST32(g_sd + 20, 1); uint32_t prim = LD32(pp);
    com(dd, DD_CREATESURFACE, 3, (ST32(g_sd + 20, 1), g_sd), pp, 0u); prim = LD32(pp);
    g_natt = 0;
    check("EnumAttachedSurfaces finds the back buffer", com(prim, S_ENUMATT, 2, 0u, 0x401300u) == 0 && g_natt == 1 && g_attached && g_attached != prim);
    uint32_t back = g_attached;
    check("Flip(primary) -> DD_OK, Flip(back) -> not flippable", com(prim, S_FLIP, 2, 0u, 1u) == 0 && com(back, S_FLIP, 2, 0u, 1u) != 0);
    check("GetSurfaceDesc(back): 64x48, 32 bits, pitch 256", com(back, S_GETDESC, 1, g_sd) == 0 && LD32(g_sd + 12) == 64 && LD32(g_sd + 8) == 48 && LD32(g_sd + 72 + 12) == 32 && LD32(g_sd + 16) == 256);

    /* z buffer + device */
    g_npf = 0;
    check("EnumZBufferFormats: 3 z formats", com(d3d, T_ENUMZ, 3, gHAL, 0x401200u, 0u) == 0 && g_npf == 3 && (g_pf[0][0] & 0x400u) && g_pf[0][1] == 16);
    sd(0x1007u, 64, 48, 0x20000u); sd_pf(0x400u, 16, 0, 0xFFFF, 0, 0);
    check("CreateSurface z buffer 16 bit", com(dd, DD_CREATESURFACE, 3, g_sd, pp, 0u) == 0);
    uint32_t zb = LD32(pp);
    check("AddAttachedSurface(z) to the back buffer", com(back, S_ADDATT, 1, zb) == 0);
    check("CreateDevice(HAL, back buffer)", com(d3d, T_CREATEDEVICE, 3, gHAL, back, pp) == 0 && LD32(pp));
    uint32_t dev = LD32(pp);
    g_npf = 0;
    check("EnumTextureFormats: 8888, 1555, 4444, 565, DXT1, DXT3, DXT5", com(dev, V_ENUMTEX, 2, 0x401200u, 0u) == 0 && g_npf == 7 && g_pf[0][1] == 32 && g_pf[0][2] == 0xFF000000u && (g_pf[4][0] & 4u));
    uint32_t vp = buf; memset(g_mem + vp, 0, 24); ST32(vp + 8, 64); ST32(vp + 12, 48); ST32(vp + 20, fbits(1.f));
    check("SetViewport 64x48", com(dev, V_SETVIEWPORT, 1, vp) == 0);
    com(back, S_LOCK, 4, 0u, g_sd, 1u, 0u); g_target_mem = LD32(g_sd + 36); g_pitch = LD32(g_sd + 16); com(back, S_UNLOCK, 1, 0u);
    check("Lock(back) gives memory and pitch", g_target_mem != 0 && g_pitch == 256);

    printf("Rasterizer:\n");
    com(dev, V_SETRS, 2, 7u, 1u); com(dev, V_SETRS, 2, 22u, 1u);       /* ZENABLE, CULL_NONE */
    check("Clear(target blue, z 1.0)", com(dev, V_CLEAR, 6, 0u, 0u, 3u, 0xFF0000FFu, fbits(1.f), 0u) == 0 && px(5, 5) == 0x0000FF && px(63, 47) == 0x0000FF);
    tlv(0, 0, 0, 0.5f, 0xFFFF0000u, 0, 0, 0); tlv(1, 32, 0, 0.5f, 0xFFFF0000u, 0, 0, 0); tlv(2, 0, 32, 0.5f, 0xFFFF0000u, 0, 0, 0);
    com(dev, V_DRAW, 5, 4u, 0x1C4u, g_vb, 3u, 0u);
    check("red triangle: inside red, outside blue", px(2, 2) == 0xFF0000 && px(30, 30) == 0x0000FF && px(0, 0) == 0xFF0000);
    check("  top-left rule: right/bottom edge pixels excluded", px(31, 0) == 0xFF0000 && px(32, 0) == 0x0000FF && px(0, 32) == 0x0000FF);
    /* a quad of two triangles with additive blending: every pixel exactly once */
    com(dev, V_CLEAR, 6, 0u, 0u, 3u, 0xFF000000u, fbits(1.f), 0u);
    com(dev, V_SETRS, 2, 27u, 1u); com(dev, V_SETRS, 2, 19u, 2u); com(dev, V_SETRS, 2, 20u, 2u); com(dev, V_SETRS, 2, 7u, 0u);
    quad(dev, 4, 4, 20, 20, 0.5f, 0xFF404040u, 0);
    { int ok = 1; for (int y = 0; y < 48; ++y) for (int x = 0; x < 64; ++x) { uint32_t want = (x >= 4 && x < 20 && y >= 4 && y < 20) ? 0x404040u : 0; if (px(x, y) != want) ok = 0; } check("quad 4..20 with ONE/ONE: each pixel drawn exactly once", ok); }
    com(dev, V_SETRS, 2, 27u, 0u); com(dev, V_SETRS, 2, 7u, 1u);
    /* z test */
    com(dev, V_CLEAR, 6, 0u, 0u, 3u, 0xFF000000u, fbits(1.f), 0u);
    quad(dev, 0, 0, 16, 16, 0.5f, 0xFF00FF00u, 0); quad(dev, 8, 8, 24, 24, 0.7f, 0xFFFF0000u, 0);
    check("z LESSEQUAL: nearer green stays, red fills the rest", px(10, 10) == 0x00FF00 && px(20, 20) == 0xFF0000);
    com(dev, V_SETRS, 2, 14u, 0u); quad(dev, 30, 0, 40, 10, 0.1f, 0xFFFFFFFFu, 0); com(dev, V_SETRS, 2, 14u, 1u);
    quad(dev, 30, 0, 40, 10, 0.9f, 0xFF00FF00u, 0);
    check("ZWRITEENABLE 0 leaves the depth unchanged", px(35, 5) == 0x00FF00);
    /* alpha blend */
    com(dev, V_CLEAR, 6, 0u, 0u, 3u, 0xFF0000FFu, fbits(1.f), 0u);
    com(dev, V_SETRS, 2, 27u, 1u); com(dev, V_SETRS, 2, 19u, 5u); com(dev, V_SETRS, 2, 20u, 6u);
    com(dev, V_SETTSS, 3, 0u, 4u, 3u); com(dev, V_SETTSS, 3, 0u, 5u, 0u);      /* ALPHAOP SELECTARG2? arg2 = current(diffuse) */
    quad(dev, 0, 0, 16, 16, 0.5f, 0x80FF0000u, 0);
    { uint32_t p = px(5, 5); check("SRCALPHA/INVSRCALPHA, alpha 0x80: red over blue mixes", ((p >> 16) & 255) >= 0x7E && ((p >> 16) & 255) <= 0x81 && (p & 255) >= 0x7E && (p & 255) <= 0x81); }
    com(dev, V_SETRS, 2, 27u, 0u);
    /* alpha test */
    com(dev, V_SETRS, 2, 15u, 1u); com(dev, V_SETRS, 2, 24u, 0x90u); com(dev, V_SETRS, 2, 25u, 7u);   /* GREATEREQUAL 0x90 */
    quad(dev, 20, 0, 30, 10, 0.4f, 0x80FFFFFFu, 0);
    check("alpha test GREATEREQUAL 0x90 rejects alpha 0x80", px(25, 5) == 0x0000FF);
    com(dev, V_SETRS, 2, 15u, 0u);
    /* vertex fog: specular alpha 0 -> all fog color */
    com(dev, V_SETRS, 2, 28u, 1u); com(dev, V_SETRS, 2, 35u, 0u); com(dev, V_SETRS, 2, 34u, 0x00808080u);
    quad(dev, 40, 0, 50, 10, 0.4f, 0xFFFF0000u, 0x00000000u);
    check("vertex fog (specular alpha 0) -> fog color", px(45, 5) == 0x808080);
    /* table fog, linear, w based: rhw 1 => w 1 between start 0 and end 2 -> half */
    com(dev, V_SETRS, 2, 35u, 3u); com(dev, V_SETRS, 2, 36u, fbits(0.f)); com(dev, V_SETRS, 2, 37u, fbits(2.f)); com(dev, V_SETRS, 2, 34u, 0u);
    quad(dev, 50, 0, 60, 10, 0.4f, 0xFFFFFFFFu, 0xFF000000u);
    { uint32_t p = px(55, 5) & 255; check("table fog LINEAR, w 1 of 0..2 -> half fogged", p >= 0x7E && p <= 0x81); }
    com(dev, V_SETRS, 2, 28u, 0u);

    printf("Textures:\n");
    sd(0x1007u, 4, 4, 0x1000u); sd_pf(0x41u, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u);
    check("CreateSurface texture 4x4 ARGB8888", com(dd, DD_CREATESURFACE, 3, g_sd, pp, 0u) == 0);
    uint32_t tex = LD32(pp);
    com(tex, S_LOCK, 4, 0u, g_sd, 1u, 0u);
    { uint32_t m = LD32(g_sd + 36), pt = LD32(g_sd + 16);
      for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) ST32(m + (uint32_t)y * pt + 4u * (uint32_t)x, (x < 2) == (y < 2) ? 0xFFFFFFFFu : 0xFF00FF00u); }
    com(tex, S_UNLOCK, 1, 0u);
    com(dev, V_SETTSS, 3, 0u, 4u, 2u); com(dev, V_SETTSS, 3, 0u, 5u, 2u);       /* ALPHAOP SELECTARG1 texture */
    com(dev, V_SETTEX, 2, 0u, tex);
    com(dev, V_CLEAR, 6, 0u, 0u, 3u, 0xFF000000u, fbits(1.f), 0u);
    quad(dev, 0, 0, 16, 16, 0.5f, 0xFFFFFFFFu, 0);
    check("texture MODULATE white diffuse, point: checker quadrants", px(2, 2) == 0xFFFFFF && px(12, 2) == 0x00FF00 && px(2, 12) == 0x00FF00 && px(12, 12) == 0xFFFFFF);
    quad(dev, 20, 0, 36, 16, 0.5f, 0xFFFF0000u, 0);
    check("texture x red diffuse -> red / black", px(22, 2) == 0xFF0000 && px(32, 2) == 0x000000);
    com(dev, V_SETTSS, 3, 0u, 16u, 2u); com(dev, V_SETTSS, 3, 0u, 17u, 2u);    /* bilinear */
    quad(dev, 40, 0, 56, 16, 0.5f, 0xFFFFFFFFu, 0);
    { uint32_t p = px(48, 2); check("bilinear: the column at the colour edge is a blend", ((p >> 16) & 255) > 0x20 && ((p >> 16) & 255) < 0xE0); }
    com(dev, V_SETTSS, 3, 0u, 16u, 1u); com(dev, V_SETTSS, 3, 0u, 17u, 1u);
    /* color key: white texels keyed out */
    ST32(buf, 0xFFFFFFu); ST32(buf + 4, 0xFFFFFFu);
    check("SetColorKey(SRCBLT, white)", com(tex, S_SETCK, 2, 8u, buf) == 0);
    com(dev, V_SETRS, 2, 41u, 1u);
    com(dev, V_CLEAR, 6, 0u, 0u, 3u, 0xFF0000FFu, fbits(1.f), 0u);
    quad(dev, 0, 0, 16, 16, 0.5f, 0xFFFFFFFFu, 0);
    check("COLORKEYENABLE: keyed texels leave the target untouched", px(2, 2) == 0x0000FF && px(12, 2) == 0x00FF00);
    com(dev, V_SETRS, 2, 41u, 0u); com(dev, V_SETTEX, 2, 0u, 0u);
    /* mipmap chain */
    sd(0x21007u, 8, 8, 0x1000u | 0x8u | 0x400000u); ST32(g_sd + 24, 4); sd_pf(0x41u, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u);
    check("CreateSurface mipmap chain 8x8, 4 levels", com(dd, DD_CREATESURFACE, 3, g_sd, pp, 0u) == 0);
    { uint32_t s = LD32(pp), caps = buf; int sizes[4] = { 0 }, n = 0; ST32(caps, 0x1000u | 0x400000u); ST32(caps + 4, 0); ST32(caps + 8, 0); ST32(caps + 12, 0);
      for (;;) { com(s, S_GETDESC, 1, g_sd); if (n < 4) sizes[n] = (int)LD32(g_sd + 12); ++n; if (com(s, S_GETATT, 2, caps, pp) != 0) break; s = LD32(pp); if (n > 8) break; }
      check("  GetAttachedSurface(MIPMAP) walks 8, 4, 2, 1 then NOTFOUND", n == 4 && sizes[0] == 8 && sizes[1] == 4 && sizes[2] == 2 && sizes[3] == 1); }

    printf("Untransformed vertices:\n");
    { float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }; uint32_t m = buf + 256; memcpy(g_mem + m, id, 64);
      for (uint32_t t = 1; t <= 3; ++t) com(dev, V_SETTRANSFORM, 2, t, m); }
    com(dev, V_CLEAR, 6, 0u, 0u, 3u, 0xFF000000u, fbits(1.f), 0u);
    /* XYZ | DIFFUSE (0x42): a triangle covering the middle, then one entirely behind the near plane */
    { uint32_t v = g_vb; float p[3][3] = { { -0.5f, 0.5f, 0.5f }, { 0.5f, 0.5f, 0.5f }, { 0.f, -0.5f, 0.5f } };
      for (int i = 0; i < 3; ++i) { memcpy(g_mem + v + 16u * (uint32_t)i, p[i], 12); ST32(v + 16u * (uint32_t)i + 12, 0xFFFFFF00u); }
      com(dev, V_DRAW, 5, 4u, 0x42u, v, 3u, 0u);
      check("XYZ triangle through world/view/projection lands mid-screen", px(32, 24) == 0xFFFF00 && px(2, 2) == 0);
      for (int i = 0; i < 3; ++i) { float z = -0.5f; memcpy(g_mem + v + 16u * (uint32_t)i + 8, &z, 4); ST32(v + 16u * (uint32_t)i + 12, 0xFFFF00FFu); }
      com(dev, V_DRAW, 5, 4u, 0x42u, v, 3u, 0u);
      check("  a triangle behind the near plane is clipped away", px(32, 24) == 0xFFFF00);
      /* indexed: two triangles of a quad by index */
      float q[4][3] = { { -1, 1, 0.2f }, { -0.5f, 1, 0.2f }, { -0.5f, 0.5f, 0.2f }, { -1, 0.5f, 0.2f } };
      for (int i = 0; i < 4; ++i) { memcpy(g_mem + v + 16u * (uint32_t)i, q[i], 12); ST32(v + 16u * (uint32_t)i + 12, 0xFF00FFFFu); }
      uint32_t ix = buf + 512; uint16_t ids[6] = { 0, 1, 2, 0, 2, 3 }; memcpy(g_mem + ix, ids, 12);
      com(dev, V_DRAWIDX, 7, 4u, 0x42u, v, 4u, ix, 6u, 0u);
      check("DrawIndexedPrimitive quad in the top-left corner", px(4, 4) == 0x00FFFF && px(20, 4) == 0); }
    /* vertex buffer */
    ST32(buf, 16); ST32(buf + 4, 0); ST32(buf + 8, 0x1C4u); ST32(buf + 12, 8);
    check("CreateVertexBuffer(TLVERTEX x 8)", com(d3d, T_CREATEVB, 3, buf, pp, 0u) == 0);
    { uint32_t vb = LD32(pp), mp = buf + 64; com(vb, VB_LOCK, 3, 0u, mp, 0u); uint32_t m = LD32(mp); uint32_t save = g_vb; g_vb = m;
      tlv(4, 40, 30, 0.1f, 0xFFFF8000u, 0, 0, 0); tlv(5, 60, 30, 0.1f, 0xFFFF8000u, 0, 0, 0); tlv(6, 60, 46, 0.1f, 0xFFFF8000u, 0, 0, 0); g_vb = save;
      check("DrawPrimitiveVB(start 4, 3 vertices)", com(dev, V_DRAWVB, 5, 4u, vb, 4u, 3u, 0u) == 0 && px(58, 32) == 0xFF8000); }

    printf("Blits:\n");
    sd(0x1007u, 8, 8, 0x40u | 0x800u); sd_pf(0x40u, 16, 0xF800, 0x07E0, 0x001F, 0);
    com(dd, DD_CREATESURFACE, 3, g_sd, pp, 0u); uint32_t s16 = LD32(pp);
    memset(g_mem + buf, 0, 100); ST32(buf, 100); ST32(buf + 80, 0xF800u);
    check("Blt COLORFILL a 565 surface red", com(s16, S_BLT, 5, 0u, 0u, 0u, 0x400u, buf) == 0);
    com(s16, S_LOCK, 4, 0u, g_sd, 1u, 0u); { uint32_t m = LD32(g_sd + 36), pt = LD32(g_sd + 16); ST16(m + 3u * pt + 12u, 0x001F); } com(s16, S_UNLOCK, 1, 0u);
    ST32(buf, 0x001F); ST32(buf + 4, 0x001F); com(s16, S_SETCK, 2, 8u, buf);
    com(dev, V_CLEAR, 6, 0u, 0u, 1u, 0xFF00FF00u, 0u, 0u);
    uint32_t r = buf + 128; ST32(r, 0); ST32(r + 4, 0); ST32(r + 8, 8); ST32(r + 12, 8);
    check("BltFast(565 -> 8888, SRCCOLORKEY)", com(back, S_BLTFAST, 5, 10u, 10u, s16, r, 1u) == 0);
    check("  converted red, keyed pixel skipped", px(10, 10) == 0xFF0000 && px(16, 13) == 0x00FF00 && px(9, 10) == 0x00FF00);
    ST32(r + 16, 0); ST32(r + 20, 0); ST32(r + 24, 16); ST32(r + 28, 16);
    check("Blt stretch 8x8 -> 16x16", com(back, S_BLT, 5, r + 16, s16, 0u, 0u, 0u) == 0 && px(15, 15) == 0xFF0000 && px(13, 7) == 0x0000FF);

    printf("DXT:\n");
    /* DXT1 8x4: block 0 = red/blue with indices 0,1,2,3 in row 0 (2-colour + 2 interpolated), block 1 = punch-through */
    sd(0x1007u, 8, 4, 0x800u | 0x1000u); ST32(g_sd + 72, 32); ST32(g_sd + 76, 4u); ST32(g_sd + 80, 0x31545844u);
    check("CreateSurface DXT1 8x4 system memory", com(dd, DD_CREATESURFACE, 3, g_sd, pp, 0u) == 0);
    uint32_t dx = LD32(pp);
    check("  Lock: lpSurface + linear size 16 (2 blocks)", com(dx, S_LOCK, 4, 0u, g_sd, 1u, 0u) == 0 && LD32(g_sd + 16) == 16 && (LD32(g_sd + 4) & 0x80000u));
    { uint32_t m = LD32(g_sd + 36);
      ST16(m, 0xF800); ST16(m + 2, 0x001F); ST32(m + 4, 0xE4u);                /* c0 > c1: indices 0,1,2,3 */
      ST16(m + 8, 0x001F); ST16(m + 10, 0xF800); ST32(m + 12, 0xFFFFFFFFu); }   /* c0 <= c1, index 3 = transparent */
    com(dx, S_UNLOCK, 1, 0u);
    com(dev, V_CLEAR, 6, 0u, 0u, 1u, 0xFF00FF00u, 0u, 0u);
    check("BltFast(DXT1 -> 8888 back buffer) decompresses", com(back, S_BLTFAST, 5, 0u, 40u, dx, 0u, 0u) == 0);
    { uint32_t a = px(0, 40), b = px(1, 40), c2 = px(2, 40), d = px(3, 40), e = px(4, 41);
      check("  red, blue, 2/3 red, 1/3 red; punch-through texel black", a == 0xFF0000 && b == 0x0000FF && c2 == 0xAA0055 && d == 0x5500AA && e == 0); }
    /* DXT5 texture used directly for drawing: constant alpha 0x80 */
    sd(0x1007u, 4, 4, 0x1000u); ST32(g_sd + 72, 32); ST32(g_sd + 76, 4u); ST32(g_sd + 80, 0x35545844u);
    check("CreateSurface DXT5 texture", com(dd, DD_CREATESURFACE, 3, g_sd, pp, 0u) == 0);
    uint32_t t5 = LD32(pp); com(t5, S_LOCK, 4, 0u, g_sd, 1u, 0u);
    { uint32_t m = LD32(g_sd + 36); memset(g_mem + m, 0, 16); ST8(m, 0x80); ST8(m + 1, 0x80); ST16(m + 8, 0xFFFF); ST16(m + 10, 0xFFFF); }
    com(t5, S_UNLOCK, 1, 0u);
    com(dev, V_SETTEX, 2, 0u, t5); com(dev, V_SETRS, 2, 27u, 1u); com(dev, V_SETRS, 2, 19u, 5u); com(dev, V_SETRS, 2, 20u, 6u); com(dev, V_SETRS, 2, 7u, 0u);
    com(dev, V_SETTSS, 3, 0u, 4u, 2u); com(dev, V_SETTSS, 3, 0u, 5u, 2u);
    com(dev, V_CLEAR, 6, 0u, 0u, 1u, 0xFF000000u, 0u, 0u);
    quad(dev, 0, 0, 8, 8, 0.5f, 0xFFFFFFFFu, 0);
    { uint32_t p = px(3, 3); check("DXT5 texture: white, alpha 0x80 blended over black", (p & 255) >= 0x7F && (p & 255) <= 0x81 && ((p >> 16) & 255) >= 0x7F); }
    com(dev, V_SETRS, 2, 27u, 0u); com(dev, V_SETTEX, 2, 0u, 0u);

    printf("Lifetime:\n");
    check("Release(texture) -> refcount 0", com(tex, S_RELEASE, 0) == 0);

    printf(bad ? "%d FAILED\n" : "ALL OK\n", bad);
    return bad != 0;
}
