// Unit test for the host renderer stand-in (runtime/rt_render.c). Calls the d3d.ren exports and the RenderStruct slots
// through their magic addresses with rt_call, cdecl like the engine (the callee pops nothing), and checks the results.
// Build (MSYS2): gcc -std=gnu11 -O1 -w -Iruntime -o unit_render tests/imports/unit_render.c runtime/rt.c runtime/rt_env.c
//                runtime/rt_imports.c runtime/rt_bind.c runtime/rt_files.c runtime/rt_win.c runtime/rt_dinput.c runtime/rt_render.c runtime/rt_hostwin.c runtime/rt_thread.c -lm -lgdi32 -luser32
// Run:           ./unit_render <empty dir>
#include "rt.h"
#include "rt_host.h"
#include <stdarg.h>

const RtFunc rt_funcs[] = { { 0x401000u, 0 } };
const uint32_t rt_nfuncs = 0;
const RtFuncName rt_func_names[] = { { 0x401000u, "x" } };
const uint32_t rt_nfunc_names = 0;
const RtImport rt_imports[] = { { 0, "x", "x" } };
const uint32_t rt_nimports = 0;

static CPU cpu;
static int bad;
static void check(const char* what, int ok) { printf("  %-56s %s\n", what, ok ? "ok" : "FAIL"); bad += !ok; }
/* cdecl call fn(args...) */
static uint32_t call(uint32_t fn, int n, ...)
{
    va_list ap; va_start(ap, n);
    uint32_t esp = cpu.r[4];
    cpu.r[4] -= 4u + 4u * (uint32_t)n;
    ST32(cpu.r[4], 0xdeadbeefu);
    for (int i = 0; i < n; ++i) ST32(cpu.r[4] + 4u + 4u * (uint32_t)i, va_arg(ap, uint32_t));
    va_end(ap);
    uint32_t before = cpu.r[4];
    rt_call(&cpu, fn);
    if (cpu.r[4] != before + 4u) { printf("  FAIL fn 0x%08x pops %d bytes\n", fn, (int)(cpu.r[4] - before - 4u)); ++bad; }
    cpu.r[4] = esp;
    return cpu.r[0];
}
static uint32_t fptr(uint32_t a) { uint32_t f; f = a; return f; }
static uint32_t flt(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    rt_set_game_root(argv[1]);
    putenv("AVP2_HEADLESS=1");                                                   /* no host window in tests */
    if (rt_env_init()) return 1;
    rt_cpu_init(&cpu); rt_thread_init(&cpu);
    rt_bind_imports();

    uint32_t setup = rt_register_hostfn("RenderDLLSetup", rt_rend_RenderDLLSetup, 0);
    uint32_t getmodes = rt_register_hostfn("GetSupportedModes", rt_rend_GetSupportedModes, 0);
    uint32_t freemodes = rt_register_hostfn("FreeModeList", rt_rend_FreeModeList, 0);

    /* mode list */
    uint32_t modes = call(getmodes, 0), n = 0, has640x16 = 0, okfields = 1;
    for (uint32_t m = modes; m; m = LD32(m + 0x210)) {
        ++n;
        if (LD32(m + 0x204) == 640 && LD32(m + 0x208) == 480 && LD32(m + 0x20c) == 16) has640x16 = 1;
        if (LD32(m) != 1 || strcmp((char*)g_mem + m + 0x104, "HostRenderer")) okfields = 0;
    }
    check("GetSupportedModes: a list of 10 modes incl. 640x480x16", n == 10 && has640x16);
    check("  hardware flag and internal name set", okfields);
    call(freemodes, 1, modes);
    check("FreeModeList(NULL) is harmless", (call(freemodes, 1, 0u), 1));

    /* RenderStruct: slots 0x70..0x104 */
    uint32_t rs = rt_malloc(0x200); memset(g_mem + rs, 0, 0x200);
    call(setup, 1, rs);
    int all = 1; for (uint32_t o = 0x70; o <= 0x104; o += 4) if (!LD32(rs + o)) all = 0;
    check("RenderDLLSetup fills all 38 slots", all && LD32(rs + 0x6c) == 0 && LD32(rs + 0x108) == 0);
#define SLOT(o) fptr(LD32(rs + (o)))

    uint32_t init = rt_malloc(0x21c); memset(g_mem + init, 0, 0x21c);
    ST32(init + 4 + 0x204, 320); ST32(init + 4 + 0x208, 200); ST32(init + 4 + 0x20c, 16); ST32(init + 0x218, 0x1234);
    check("Init -> RENDER_OK", call(SLOT(0x70), 1, init) == 0);
    check("  m_RendererVersion = LTRENDER_VERSION (0xD5D)", LD32(init) == 0xD5D);
    check("  m_Mode.m_InternalName filled", !strcmp((char*)g_mem + init + 4 + 0x104, "HostRenderer"));

    uint32_t pf = rt_malloc(0x38); memset(g_mem + pf, 0xAB, 0x38);
    call(SLOT(0xcc), 1, pf);
    check("GetScreenFormat: BPP_32 ARGB8888, vptr untouched", LD32(pf) == 0xABABABABu && LD32(pf + 4) == 3 && LD32(pf + 8) == 0xFF000000u
          && LD32(pf + 12) == 0xFF0000u && LD32(pf + 0x14) == 0xFFu && LD32(pf + 0x18) == 8 && LD32(pf + 0x28) == 24 && LD32(pf + 0x34) == 0);

    /* Clear the whole screen to (255, 0, 128), then read it back through LockScreen */
    uint32_t col = rt_malloc(12); ST32(col, flt(255.f)); ST32(col + 4, flt(0.f)); ST32(col + 8, flt(128.f));
    call(SLOT(0x8c), 3, 0u, 1u, col);
    uint32_t pdata = rt_malloc(4), ppitch = rt_malloc(4);
    check("LockScreen(0,0,320,200) -> TRUE", call(SLOT(0xec), 6, 0u, 0u, 320u, 200u, pdata, ppitch) == 1);
    uint32_t scr = LD32(pdata), pitch = LD32(ppitch);
    check("  pitch 1280, pixel = cleared colour", pitch == 1280 && LD32(scr) == 0xFFFF0080u && LD32(scr + 199 * pitch + 319 * 4) == 0xFFFF0080u);
    check("  second LockScreen while locked -> FALSE", call(SLOT(0xec), 6, 0u, 0u, 1u, 1u, pdata, ppitch) == 0);
    call(SLOT(0xf0), 0);
    check("LockScreen(10,20,..) points at (10,20)", call(SLOT(0xec), 6, 10u, 20u, 30u, 40u, pdata, ppitch) == 1 && LD32(pdata) == scr + 20 * 1280 + 40);
    call(SLOT(0xf0), 0);

    /* Clear a rect without colour -> black */
    uint32_t rc = rt_malloc(16); ST32(rc, 0); ST32(rc + 4, 0); ST32(rc + 8, 2); ST32(rc + 12, 2);
    call(SLOT(0x8c), 3, rc, 1u, 0u);
    check("Clear(rect, no colour) -> black inside, untouched outside", LD32(scr) == 0xFF000000u && LD32(scr + 2 * 4) == 0xFFFF0080u);

    /* surfaces */
    check("CreateSurface(0, 5) -> NULL", call(SLOT(0xd0), 2, 0u, 5u) == 0);
    uint32_t s = call(SLOT(0xd0), 2, 4u, 4u);
    uint32_t pw = rt_malloc(4), ph = rt_malloc(4);
    call(SLOT(0xd8), 4, s, pw, ph, ppitch);
    check("CreateSurface(4,4) + GetSurfaceInfo", s && LD32(pw) == 4 && LD32(ph) == 4 && LD32(ppitch) == 16);
    uint32_t px = call(SLOT(0xdc), 1, s);
    check("LockSurface -> pixels", px != 0);
    for (int i = 0; i < 16; ++i) ST32(px + 4u * i, (i & 1) ? 0x00112233u : 0x00000000u);   /* odd pixels coloured, even = key 0 */
    call(SLOT(0xe0), 1, s);

    /* BlitToScreen 4x4 -> 8x8 at (100,50), colour key 0 */
    uint32_t sr = rt_malloc(16), dr = rt_malloc(16), req = rt_malloc(0x20);
    ST32(sr, 0); ST32(sr + 4, 0); ST32(sr + 8, 4); ST32(sr + 12, 4);
    ST32(dr, 100); ST32(dr + 4, 50); ST32(dr + 8, 108); ST32(dr + 12, 58);
    ST32(req, s); ST32(req + 4, 1); ST32(req + 8, 0); ST32(req + 0xc, sr); ST32(req + 0x10, dr);
    call(SLOT(0xf4), 1, req);
    check("BlitToScreen stretched, colour key skips key pixels",
          LD32(scr + 50 * pitch + 100 * 4) == 0xFFFF0080u && LD32(scr + 50 * pitch + 102 * 4) == 0xFF112233u && LD32(scr + 57 * pitch + 107 * 4) == 0xFF112233u
          && LD32(scr + 50 * pitch + 108 * 4) == 0xFFFF0080u);
    ST32(req + 4, 0);
    call(SLOT(0xf4), 1, req);
    check("BlitToScreen without key copies every pixel", LD32(scr + 50 * pitch + 100 * 4) == 0xFF000000u);
    ST32(dr, 316); ST32(dr + 4, 196); ST32(dr + 8, 324); ST32(dr + 12, 204);
    call(SLOT(0xf4), 1, req);
    check("BlitToScreen clips at the screen edge", LD32(scr + 199 * pitch + 319 * 4) == 0xFF112233u || LD32(scr + 199 * pitch + 319 * 4) == 0xFF000000u);

    /* BlitFromScreen: screen (100,50)-(104,54) -> surface */
    ST32(sr, 100); ST32(sr + 4, 50); ST32(sr + 8, 104); ST32(sr + 12, 54);
    ST32(dr, 0); ST32(dr + 4, 0); ST32(dr + 8, 4); ST32(dr + 12, 4);
    call(SLOT(0x104), 1, req);
    check("BlitFromScreen copies screen pixels into the surface", LD32(px) == 0xFF000000u && LD32(px + 4) == 0xFF000000u);

    /* 3D / optimized 2D state */
    check("Start3D -> 1, again -> 0", call(SLOT(0x90), 0) == 1 && call(SLOT(0x90), 0) == 0);
    check("IsIn3D -> 1", call(SLOT(0x98), 0) == 1);
    uint32_t scene = rt_malloc(64);
    check("RenderScene in 3D -> 1", call(SLOT(0xb8), 1, scene) == 1);
    check("StartOptimized2D in 3D -> 1, IsInOptimized2D -> 1", call(SLOT(0x9c), 0) == 1 && call(SLOT(0xa4), 0) == 1);
    check("RenderScene in optimized 2D -> 0", call(SLOT(0xb8), 1, scene) == 0);
    call(SLOT(0xa8), 1, 3u); uint32_t pb = rt_malloc(4);
    check("Set/GetOptimized2DBlend", call(SLOT(0xac), 1, pb) == 1 && LD32(pb) == 3);
    /* optimized 2D: LTSURFACEBLEND_ALPHA at m_Alpha 0.5 over (255,0,128); key 0x80FFFFFF = no key */
    ST32(rc, 200); ST32(rc + 4, 100); ST32(rc + 8, 204); ST32(rc + 12, 104);
    call(SLOT(0x8c), 3, rc, 1u, col);
    call(SLOT(0xa8), 1, 0u); call(SLOT(0xb0), 1, 0xFFFFFFu);
    ST32(sr, 0); ST32(sr + 4, 0); ST32(sr + 8, 4); ST32(sr + 12, 4);
    ST32(dr, 200); ST32(dr + 4, 100); ST32(dr + 8, 204); ST32(dr + 12, 104);
    ST32(req, s); ST32(req + 4, 0); ST32(req + 8, 0x80FFFFFFu); ST32(req + 0x14, flt(0.5f));
    for (int i = 0; i < 16; ++i) ST32(px + 4u * i, (i & 1) ? 0x00112233u : 0u);
    call(SLOT(0xf4), 1, req);
    check("optimized 2D ALPHA blend at m_Alpha 0.5", LD32(scr + 100 * pitch + 201 * 4) == 0xFF881059u && LD32(scr + 100 * pitch + 200 * 4) == 0xFF800040u);
    check("End3D -> 1 and leaves optimized 2D", call(SLOT(0x94), 0) == 1 && call(SLOT(0xa4), 0) == 0 && call(SLOT(0x98), 0) == 0);
    uint32_t ctx = call(SLOT(0x84), 1, 0u);
    check("CreateContext -> handle; DeleteContext", ctx != 0 && (call(SLOT(0x88), 1, ctx), 1));
    check("GetHook(\"LPDIRECTDRAW\") -> NULL", call(SLOT(0xc0), 1, rt_new_cstring("LPDIRECTDRAW")) == 0);

    /* screenshot into the game root */
    call(SLOT(0xfc), 1, rt_new_cstring("shot.bmp"));
    char path[600]; snprintf(path, sizeof path, "%s/shot.bmp", argv[1]);
    FILE* f = fopen(path, "rb"); long len = -1; unsigned char hd[2] = { 0 };
    if (f) { fread(hd, 1, 2, f); fseek(f, 0, SEEK_END); len = ftell(f); fclose(f); remove(path); }
    check("MakeScreenShot writes a 320x200 24-bit BMP", hd[0] == 'B' && hd[1] == 'M' && len == 54 + 320 * 3 * 200);

    call(SLOT(0xc4), 1, 0u);
    call(SLOT(0xd4), 1, s);
    check("DeleteSurface clears the handle", LD32(s) != 0x46525352u);
    call(SLOT(0x74), 0);

    printf(bad ? "%d FAILED\n" : "ALL OK\n", bad);
    return bad != 0;
}
