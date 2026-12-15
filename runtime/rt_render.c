// Host stand-in for d3d.ren: a software "null" renderer behind the renderer DLL's three exports.
// The engine (kernel/sys/win/render.cpp r_InitRender, dsys_interface.cpp) calls RenderDLLSetup(&RenderStruct), which
// fills the function slots at +0x70..+0x104, then RenderStruct::Init(&RenderStructInit). All slots and exports are
// cdecl (d3d.ren ends each with a plain `ret`), so every host function here is registered with pop 0.
// What it does: a 32-bit ARGB screen buffer and surfaces in guest memory, with Clear, Lock/Unlock, blits (stretch and
// colour key) and screenshots; 3D (RenderScene, textures, contexts, optimized 2D) is accepted and ignored. The deko3d
// renderer replaces this on Switch. Layouts below come from d3d.ren's machine code and the decomp:
//   RenderStructInit: +0 m_RendererVersion (= LTRENDER_VERSION 0xD5D), +4 RMode m_Mode, +0x218 m_hWnd
//   RMode (0x214 bytes): +0 m_bHardware, +4 m_RenderDLL[256], +0x104 m_InternalName[128], +0x184 m_Description[128],
//         +0x204 m_Width, +0x208 m_Height, +0x20c m_BitDepth, +0x210 m_pNext
//   PFormat: +0 vptr (not written: d3d.ren copies with the implicit operator=), +4 m_eType (BPP_32 = 3),
//         +8 m_Masks[A,R,G,B], +0x18 m_nBits[4], +0x28 m_FirstBits[4]
//   BlitRequest: +0 m_hBuffer, +4 m_BlitOptions (1 = BLIT_TRANSPARENT), +8 m_TransparentColor, +0xc m_pSrcRect,
//         +0x10 m_pDestRect; LTRect = {left, top, right, bottom}
// Environment: AVP2_SHOT=N writes frame N to avp2_frameN.bmp; AVP2_FRAMES=N exits after N frames.
#include "rt_game.h"
#include <unistd.h>
#include "rt.h"
#include "rt_host.h"
#include "rt_ddraw.h"

#define LTRENDER_VERSION 0xD5Du
#define RENDER_OK 0u
#define BPP_32 3u
#define SURF_MAGIC 0x46525352u                      /* "RSRF" */
#define CLEARSCREEN_SCREEN 1u
#define BLIT_TRANSPARENT 1u

uint32_t rt_map_guest_path(uint32_t gpath, char* out, size_t outn);    /* rt_files.c */

static uint32_t g_struct;                           /* guest RenderStruct */
static uint32_t g_w = 640, g_h = 480, g_screen;     /* screen buffer: g_w*g_h ARGB in guest memory */
static uint32_t g_frames, g_in3d, g_in2d, g_blend, g_color = 0xFFFFFFFFu, g_locked;
static uint32_t g_lock_l, g_lock_t;

#define A(i) IARG(c, i)
static float LDF(uint32_t a) { uint32_t v = LD32(a); float f; memcpy(&f, &v, 4); return f; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---------------- surfaces: header {magic, w, h, pitch, pixels} in guest memory ---------------- */
static int surf_ok(uint32_t s) { return s && LD32(s) == SURF_MAGIC; }
static uint32_t surf_new(uint32_t w, uint32_t h)
{
    uint32_t pix = rt_malloc(w * h * 4u); if (!pix) return 0;
    memset(g_mem + pix, 0, (size_t)w * h * 4u);
    uint32_t s = rt_malloc(20); if (!s) { rt_free(pix); return 0; }
    ST32(s, SURF_MAGIC); ST32(s + 4, w); ST32(s + 8, h); ST32(s + 12, w * 4u); ST32(s + 16, pix);
    return s;
}
static void surf_free(uint32_t s) { if (!surf_ok(s)) return; rt_free(LD32(s + 16)); ST32(s, 0); rt_free(s); }

static void screen_alloc(uint32_t w, uint32_t h)
{
    if (g_screen) rt_free(g_screen);
    g_w = w ? w : 640; g_h = h ? h : 480;
    g_screen = rt_malloc(g_w * g_h * 4u);
    if (g_screen) memset(g_mem + g_screen, 0, (size_t)g_w * g_h * 4u);
}

/* optimized-2D blend (d3d.ren draws a textured quad): src = texel * colour, alpha = m_Alpha, blend modes =
   LTSurfaceBlend (0 ALPHA src*a+dst*(1-a), 1 SOLID, 2 ADD, 3 MULTIPLY, 4 MULTIPLY2, 5 MASK, 6 MASKADD) */
static int g_bmode = -1;            /* -1: plain copy (DirectDraw Blt) */
static uint32_t g_bcol = 0xFFFFFFFFu, g_balpha = 255;
static uint32_t blend_px(uint32_t s, uint32_t d)
{
    if (g_bmode < 0) return s | 0xFF000000u;
    uint32_t out = 0xFF000000u, a = g_balpha;
    for (int sh = 0; sh < 24; sh += 8) {
        uint32_t sc = ((s >> sh) & 255u) * ((g_bcol >> sh) & 255u) / 255u, dc = (d >> sh) & 255u, r;
        switch (g_bmode) {
        case 0: r = (sc * a + dc * (255u - a)) / 255u; break;
        case 2: r = sc + dc; break;
        case 3: r = sc * dc / 255u; break;
        case 4: r = 2u * sc * dc / 255u; break;
        case 5: r = dc * (255u - sc) / 255u; break;
        case 6: r = sc + dc * (255u - sc) / 255u; break;
        default: r = sc; break;
        }
        out |= (r > 255u ? 255u : r) << sh;
    }
    return out;
}

/* copy (stretching, nearest) src rect of a W x H buffer at pitch sp into the dst rect of another; key = colour key or ~0 */
static void blit(uint32_t sp_base, uint32_t sw, uint32_t sh, uint32_t spitch, int sl, int st, int sr, int sb,
                 uint32_t dp_base, uint32_t dw, uint32_t dh, uint32_t dpitch, int dl, int dt, int dr, int db, uint32_t key, int keyed)
{
    if (sr <= sl || sb <= st || dr <= dl || db <= dt) return;
    int dwid = dr - dl, dhei = db - dt, swid = sr - sl, shei = sb - st;
    for (int y = clampi(dt, 0, (int)dh); y < clampi(db, 0, (int)dh); ++y) {
        int sy = st + (int)((int64_t)(y - dt) * shei / dhei); if (sy < 0 || sy >= (int)sh) continue;
        for (int x = clampi(dl, 0, (int)dw); x < clampi(dr, 0, (int)dw); ++x) {
            int sx = sl + (int)((int64_t)(x - dl) * swid / dwid); if (sx < 0 || sx >= (int)sw) continue;
            uint32_t v = LD32(sp_base + (uint32_t)sy * spitch + (uint32_t)sx * 4u);
            if (keyed && (v & 0xFFFFFFu) == (key & 0xFFFFFFu)) continue;
            uint32_t da = dp_base + (uint32_t)y * dpitch + (uint32_t)x * 4u;
            ST32(da, blend_px(v, g_bmode >= 0 ? LD32(da) : 0));
        }
    }
}
static void rect_at(uint32_t r, int* l, int* t, int* rr, int* b, int w, int h)
{
    if (!r) { *l = 0; *t = 0; *rr = w; *b = h; return; }
    *l = (int)LD32(r); *t = (int)LD32(r + 4); *rr = (int)LD32(r + 8); *b = (int)LD32(r + 12);
}

static int write_bmp_px(const char* path, const uint32_t* px, uint32_t g_w, uint32_t g_h, uint32_t pitch)
{
    if (!px) return 0;
    FILE* f = fopen(path, "wb"); if (!f) return 0;
    uint32_t row = (g_w * 3u + 3u) & ~3u, img = row * g_h;
    uint8_t hd[54] = { 'B', 'M' };
    uint32_t v[] = { 54u + img, 0, 54, 40, g_w, g_h };
    memcpy(hd + 2, &v[0], 4); memcpy(hd + 10, &v[2], 4); memcpy(hd + 14, &v[3], 4); memcpy(hd + 18, &v[4], 4); memcpy(hd + 22, &v[5], 4);
    hd[26] = 1; hd[28] = 24; memcpy(hd + 34, &img, 4);
    fwrite(hd, 1, 54, f);
    uint8_t* line = (uint8_t*)calloc(1, row);
    for (uint32_t y = 0; y < g_h; ++y) {
        uint32_t sy = g_h - 1u - y;
        for (uint32_t x = 0; x < g_w; ++x) {
            uint32_t p = px[sy * pitch + x];
            line[x * 3] = (uint8_t)p; line[x * 3 + 1] = (uint8_t)(p >> 8); line[x * 3 + 2] = (uint8_t)(p >> 16);
        }
        fwrite(line, 1, row, f);
    }
    free(line); fclose(f); return 1;
}
static int write_bmp(const char* path) { return g_screen ? write_bmp_px(path, (const uint32_t*)(g_mem + g_screen), g_w, g_h, g_w) : 0; }

/* ---------------- RenderStruct slots ---------------- */
static uint32_t s_Init(CPU* c)
{
    uint32_t in = A(0), mode = in + 4;
    ST32(in, LTRENDER_VERSION);
    screen_alloc(LD32(mode + 0x204), LD32(mode + 0x208));
    if (!g_screen) return 1;
    strncpy((char*)g_mem + mode + 0x104, "HostRenderer", 127);
    strncpy((char*)g_mem + mode + 0x184, "Host software renderer (no 3D)", 127);
    g_in3d = g_in2d = g_locked = 0; g_frames = 0;
    fprintf(stderr, "[render] Init %ux%ux%u hWnd=0x%x\n", g_w, g_h, LD32(mode + 0x20c), LD32(in + 0x218));
    return RENDER_OK;
}
static uint32_t s_Term(CPU* c) { (void)c; if (g_screen) rt_free(g_screen); g_screen = 0; fprintf(stderr, "[render] Term after %u frames\n", g_frames); return 0; }
static uint32_t s_nop(CPU* c) { (void)c; return 0; }
static uint32_t s_true(CPU* c) { (void)c; return 1; }
static uint32_t s_CreateContext(CPU* c) { (void)c; uint32_t h = rt_malloc(16); if (h) memset(g_mem + h, 0, 16); return h; }
static uint32_t s_DeleteContext(CPU* c) { if (A(0)) rt_free(A(0)); return 0; }
static uint32_t s_Clear(CPU* c)
{
    uint32_t r = A(0), flags = A(1), col = A(2);
    if (!g_screen || !(flags & CLEARSCREEN_SCREEN)) return 0;
    uint32_t v = 0xFF000000u;
    if (col) {
        int cr = clampi((int)LDF(col), 0, 255), cg = clampi((int)LDF(col + 4), 0, 255), cb = clampi((int)LDF(col + 8), 0, 255);
        v |= (uint32_t)cr << 16 | (uint32_t)cg << 8 | (uint32_t)cb;
    }
    int l, t, rr, b; rect_at(r, &l, &t, &rr, &b, (int)g_w, (int)g_h);
    l = clampi(l, 0, (int)g_w); rr = clampi(rr, 0, (int)g_w); t = clampi(t, 0, (int)g_h); b = clampi(b, 0, (int)g_h);
    for (int y = t; y < b; ++y) for (int x = l; x < rr; ++x) ST32(g_screen + ((uint32_t)y * g_w + (uint32_t)x) * 4u, v);
    return 0;
}
static uint32_t s_Start3D(CPU* c) { (void)c; if (g_in3d) return 0; g_in3d = 1; return 1; }
static uint32_t s_End3D(CPU* c) { (void)c; if (!g_in3d) return 0; g_in3d = 0; g_in2d = 0; return 1; }
static uint32_t s_IsIn3D(CPU* c) { (void)c; return g_in3d; }
static uint32_t s_StartOpt2D(CPU* c) { (void)c; if (!g_in3d || g_in2d) return 0; g_in2d = 1; return 1; }
static uint32_t s_EndOpt2D(CPU* c) { (void)c; g_in2d = 0; return 0; }
static uint32_t s_IsInOpt2D(CPU* c) { (void)c; return g_in2d; }
static uint32_t s_SetBlend(CPU* c) { g_blend = A(0); return 1; }
static uint32_t s_GetBlend(CPU* c) { if (A(0)) ST32(A(0), g_blend); return 1; }
static uint32_t s_SetColor(CPU* c) { g_color = 0xFF000000u | (A(0) & 0xFFFFFFu); return 1; }
static uint32_t s_GetColor(CPU* c) { if (A(0)) ST32(A(0), g_color); return 1; }
static uint32_t s_RenderScene(CPU* c) { return A(0) && g_in3d && !g_in2d; }
static int shot_wanted(uint32_t frame)
{
    const char* e = getenv("AVP2_SHOT");                         /* one frame number or a comma list */
    for (const char* s = e; s && *s; ) { char* q; unsigned long f = strtoul(s, &q, 10); if (q == s) break; if (f == frame) return 1; s = *q == ',' ? q + 1 : q; }
    return 0;
}
int rt_render_shot_next(void) { return shot_wanted(g_frames + 1); }   /* the frame about to be presented */
void rt_render_frame(const uint32_t* argb, uint32_t w, uint32_t h, uint32_t pitch)
{
#ifndef __SWITCH__
    {   /* AVP2_FPS=N: at most N frames a second, so that a test run's frame numbers mean the same time on every run */
        static int fps = -1; static uint64_t next; if (fps < 0) { const char* e = getenv("AVP2_FPS"); fps = e ? atoi(e) : 0; }
        if (fps > 0) { uint64_t t = rt_now_us(); if (next > t) usleep((unsigned)(next - t)); t = rt_now_us(); next = (next + 100000 > t ? next : t) + 1000000u / (unsigned)fps; }
    }
#endif
    static uint32_t ow, oh;
    if (w != ow || h != oh) { ow = w; oh = h; if (rt_host_window_open(w, h)) fprintf(stderr, "[render] showing the screen in a host window (AVP2_HEADLESS=1 to disable)\n"); }
    ++g_frames;
    if (argb) rt_host_present(argb, w, h, pitch);   /* NULL: a GPU backend already showed the frame */
    rt_host_pump(); rt_input_script_tick(g_frames);
    {   static double t0, r0, d0, p0; static uint32_t n0, f0; static double ft0, bs0, bm0;
        if (g_frames == 1 || g_frames % 100 == 0) {
            double t = rr_now();
            if (t0 > 0) fprintf(stderr, "[render] frame %u: %.1f ms/frame, rasterizer %.1f ms/frame (texture decode %.1f ms, %.0f decodes, %.0f ktexels per frame, %.1f flushes; flush %.1f ms, workers busy avg %.1f max %.1f ms)\n", g_frames, (t - t0) * 10.0, (rr_time - r0) * 10.0, (rr_dec_time - d0) * 10.0, (rr_dec_n - n0) / 100.0, (rr_dec_px - p0) / 100000.0, (rr_nflush - f0) / 100.0, (rr_flush_time - ft0) * 10.0, g_nthreads_dbg() ? (rr_busy_sum - bs0) * 10.0 / g_nthreads_dbg() : 0.0, (rr_busy_max - bm0) * 10.0);
            else fprintf(stderr, "[render] frame %u\n", g_frames);
            { void rt_audio_log(void); void mus_log(void); rt_audio_log(); mus_log(); rt_heap_log(); }
            t0 = t; r0 = rr_time; d0 = rr_dec_time; p0 = rr_dec_px; n0 = rr_dec_n; f0 = rr_nflush; ft0 = rr_flush_time; bs0 = rr_busy_sum; bm0 = rr_busy_max;
        }
    }
    const char* e;
    int shot = shot_wanted(g_frames);
    if (shot && argb) {
#ifdef __SWITCH__
        char p[64]; snprintf(p, sizeof p, GAME_DIR "/avp2_frame%u.bmp", g_frames);
#else
        char p[64]; snprintf(p, sizeof p, "avp2_frame%u.bmp", g_frames);
#endif
        fprintf(stderr, "[render] %s %s\n", write_bmp_px(p, argb, w, h, pitch) ? "wrote" : "could not write", p);
    }
    e = getenv("AVP2_FRAMES");
    if (e && g_frames >= (uint32_t)atoi(e)) { fprintf(stderr, "[render] AVP2_FRAMES=%s reached, exiting\n", e); fflush(stderr); exit(0); }
}
static uint32_t s_SwapBuffers(CPU* c)
{
    (void)c;
    if (g_screen) rt_render_frame((const uint32_t*)(g_mem + g_screen), g_w, g_h, g_w);
    return 0;
}
static uint32_t s_GetScreenFormat(CPU* c)
{
    uint32_t p = A(0); if (!p) return 0;
    static const uint32_t masks[4] = { 0xFF000000u, 0x00FF0000u, 0x0000FF00u, 0x000000FFu }, first[4] = { 24, 16, 8, 0 };
    ST32(p + 4, BPP_32);
    for (int i = 0; i < 4; ++i) { ST32(p + 8 + 4u * i, masks[i]); ST32(p + 0x18 + 4u * i, 8); ST32(p + 0x28 + 4u * i, first[i]); }
    return 0;
}
static uint32_t s_CreateSurface(CPU* c) { int w = (int)A(0), h = (int)A(1); if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return 0; return surf_new((uint32_t)w, (uint32_t)h); }
static uint32_t s_DeleteSurface(CPU* c) { surf_free(A(0)); return 0; }
static uint32_t s_GetSurfaceInfo(CPU* c)
{
    uint32_t s = A(0); if (!surf_ok(s)) return 0;
    if (A(1)) ST32(A(1), LD32(s + 4));
    if (A(2)) ST32(A(2), LD32(s + 8));
    if (A(3)) ST32(A(3), LD32(s + 12));
    return 0;
}
static uint32_t s_LockSurface(CPU* c) { uint32_t s = A(0); return surf_ok(s) ? LD32(s + 16) : 0; }
static uint32_t s_LockScreen(CPU* c)
{
    int l = (int)A(0), t = (int)A(1);
    if (!g_screen || g_locked || l < 0 || t < 0 || l >= (int)g_w || t >= (int)g_h) return 0;
    g_locked = 1; g_lock_l = (uint32_t)l; g_lock_t = (uint32_t)t;
    if (A(4)) ST32(A(4), g_screen + (g_lock_t * g_w + g_lock_l) * 4u);
    if (A(5)) ST32(A(5), g_w * 4u);
    return 1;
}
static uint32_t s_UnlockScreen(CPU* c) { (void)c; g_locked = 0; return 0; }
static uint32_t s_BlitToScreen(CPU* c)
{
    uint32_t r = A(0); if (!r || !g_screen) return 0;
    uint32_t s = LD32(r); if (!surf_ok(s)) return 0;
    uint32_t sw = LD32(s + 4), sh = LD32(s + 8);
    int sl, st, sr, sb, dl, dt, dr, db;
    rect_at(LD32(r + 0xc), &sl, &st, &sr, &sb, (int)sw, (int)sh);
    rect_at(LD32(r + 0x10), &dl, &dt, &dr, &db, (int)g_w, (int)g_h);
    /* in optimized 2D (between Start/EndOptimized2D inside 3D) d3d.ren draws a blended quad: colour key = alpha 0
       unless the key has bit 31 set (0x80FFFFFF never matches a pixel); outside it, a DirectDraw Blt (key if BLIT_TRANSPARENT) */
    uint32_t key = LD32(r + 8), keyed;
    float alpha = LDF(r + 0x14);
    if (g_in2d && g_in3d) {
        keyed = !(key >> 24);
        g_bmode = (int)g_blend; g_bcol = g_color;
        g_balpha = alpha >= 1.0f ? 255u : alpha <= 0.0f ? 0u : (uint32_t)(alpha * 255.0f);
        if (g_bmode == 1 || g_bmode > 6) { g_bmode = 1; }
    } else keyed = (LD32(r + 4) & BLIT_TRANSPARENT) != 0;
    if (getenv("AVP2_RENDER_LOG")) {
        static int n; if (n++ < 40) {
            uint32_t nz = 0, pix = LD32(s + 16), first = 0;
            for (uint32_t i = 0; i < sw * sh; ++i) { uint32_t v = LD32(pix + 4 * i); if (v & 0xFFFFFFu) { if (!nz) first = v; ++nz; } }
            fprintf(stderr, "[render] blit #%d surf %ux%u (%u non-black, first %08x) src %d,%d-%d,%d -> dst %d,%d-%d,%d opt %x key %08x"
                    " alpha %.3f 2d %u blend %u colour %08x\n", n, sw, sh, nz, first, sl, st, sr, sb, dl, dt, dr, db, LD32(r + 4), key,
                    (double)alpha, g_in2d && g_in3d, g_blend, g_color);
        }
    }
    blit(LD32(s + 16), sw, sh, LD32(s + 12), sl, st, sr, sb, g_screen, g_w, g_h, g_w * 4u, dl, dt, dr, db, key, (int)keyed);
    g_bmode = -1;
    return 0;
}
static uint32_t s_WarpToScreen(CPU* c) { (void)c; return 0; }
static uint32_t s_BlitFromScreen(CPU* c)
{
    uint32_t r = A(0); if (!r || !g_screen) return 0;
    uint32_t s = LD32(r); if (!surf_ok(s)) return 0;
    uint32_t sw = LD32(s + 4), sh = LD32(s + 8);
    int sl, st, sr, sb, dl, dt, dr, db;
    rect_at(LD32(r + 0xc), &sl, &st, &sr, &sb, (int)g_w, (int)g_h);
    rect_at(LD32(r + 0x10), &dl, &dt, &dr, &db, (int)sw, (int)sh);
    blit(g_screen, g_w, g_h, g_w * 4u, sl, st, sr, sb, LD32(s + 16), sw, sh, LD32(s + 12), dl, dt, dr, db, 0, 0);
    return 0;
}
static uint32_t s_MakeScreenShot(CPU* c)
{
    char p[900]; rt_map_guest_path(A(0), p, sizeof p);
    fprintf(stderr, "[render] ScreenShot %s: %s\n", p, write_bmp(p) ? "ok" : "failed");
    return 0;
}

typedef struct { uint32_t ofs; const char* name; RtImpFn fn; } Slot;
static const Slot g_slots[] = {
    { 0x70, "Init", s_Init }, { 0x74, "Term", s_Term }, { 0x78, "BindTexture", s_nop }, { 0x7c, "UnbindTexture", s_nop },
    { 0x80, "RebindLightmaps", s_nop }, { 0x84, "CreateContext", s_CreateContext }, { 0x88, "DeleteContext", s_DeleteContext },
    { 0x8c, "Clear", s_Clear }, { 0x90, "Start3D", s_Start3D }, { 0x94, "End3D", s_End3D }, { 0x98, "IsIn3D", s_IsIn3D },
    { 0x9c, "StartOptimized2D", s_StartOpt2D }, { 0xa0, "EndOptimized2D", s_EndOpt2D }, { 0xa4, "IsInOptimized2D", s_IsInOpt2D },
    { 0xa8, "SetOptimized2DBlend", s_SetBlend }, { 0xac, "GetOptimized2DBlend", s_GetBlend },
    { 0xb0, "SetOptimized2DColor", s_SetColor }, { 0xb4, "GetOptimized2DColor", s_GetColor },
    { 0xb8, "RenderScene", s_RenderScene }, { 0xbc, "RenderCommand", s_nop }, { 0xc0, "GetHook", s_nop },
    { 0xc4, "SwapBuffers", s_SwapBuffers }, { 0xc8, "GetInfoFlags", s_nop }, { 0xcc, "GetScreenFormat", s_GetScreenFormat },
    { 0xd0, "CreateSurface", s_CreateSurface }, { 0xd4, "DeleteSurface", s_DeleteSurface }, { 0xd8, "GetSurfaceInfo", s_GetSurfaceInfo },
    { 0xdc, "LockSurface", s_LockSurface }, { 0xe0, "UnlockSurface", s_nop }, { 0xe4, "OptimizeSurface", s_true },
    { 0xe8, "UnoptimizeSurface", s_nop }, { 0xec, "LockScreen", s_LockScreen }, { 0xf0, "UnlockScreen", s_UnlockScreen },
    { 0xf4, "BlitToScreen", s_BlitToScreen }, { 0xf8, "WarpToScreen", s_WarpToScreen }, { 0xfc, "MakeScreenShot", s_MakeScreenShot },
    { 0x100, "ReadConsoleVariables", s_nop }, { 0x104, "BlitFromScreen", s_BlitFromScreen },
};
#define NSLOTS (sizeof g_slots / sizeof g_slots[0])
static uint32_t g_slot_addr[NSLOTS];

/* ---------------- the DLL exports ---------------- */
uint32_t rt_rend_RenderDLLSetup(CPU* c)
{
    g_struct = A(0); if (!g_struct) return 0;
    for (size_t i = 0; i < NSLOTS; ++i) {
        if (!g_slot_addr[i]) g_slot_addr[i] = rt_register_hostfn(g_slots[i].name, g_slots[i].fn, 0);
        ST32(g_struct + g_slots[i].ofs, g_slot_addr[i]);
    }
    return 0;
}
uint32_t rt_rend_GetSupportedModes(CPU* c)
{
    (void)c;
    static const uint32_t modes[][2] = { { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 960 }, { 1280, 720 } };
    uint32_t head = 0;
    for (int bpp = 16; bpp <= 32; bpp += 16)
        for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
            uint32_t m = rt_malloc(0x214); if (!m) return head;
            memset(g_mem + m, 0, 0x214);
            ST32(m, 1);
            strcpy((char*)g_mem + m + 4, "d3d.ren");
            strcpy((char*)g_mem + m + 0x104, "HostRenderer");
            strcpy((char*)g_mem + m + 0x184, "Host software renderer (no 3D)");
            ST32(m + 0x204, modes[i][0]); ST32(m + 0x208, modes[i][1]); ST32(m + 0x20c, (uint32_t)bpp);
            ST32(m + 0x210, head); head = m;
        }
    return head;
}
uint32_t rt_rend_FreeModeList(CPU* c)
{
    uint32_t m = A(0);
    while (m) { uint32_t n = LD32(m + 0x210); rt_free(m); m = n; }
    return 0;
}
uint32_t rt_render_frames(void) { return g_frames; }   /* frames presented so far (Switch profiler) */
