// Fake DirectDraw 7 / Direct3D 7 for the lifted d3d.ren.
// COM objects live in guest memory: {vtable, kind, index}; the vtables point at host functions registered with
// rt_register_hostfn (stdcall, `this` is argument 0). Surfaces keep their pixels in guest memory, so the renderer's
// Lock/Unlock code works unchanged; the 3D device hands triangles to the software rasterizer in rt_raster.c.
// What d3d.ren uses (sys/d3d/d3d_init.cpp, d3d_texture.cpp, d3d_surface.cpp, common_init.cpp of the decomp):
//   DirectDrawEnumerateA, DirectDrawCreate + QueryInterface(IDirectDraw4) + EnumDisplayModes (mode list),
//   DirectDrawCreateEx(IDirectDraw7), SetCooperativeLevel, SetDisplayMode, QueryInterface(IDirect3D7),
//   CreateSurface (primary + flip chain, windowed primary + offscreen, z buffer, textures with mipmap chains,
//   system-memory surfaces), EnumZBufferFormats, CreateDevice, EnumTextureFormats, Set/GetRenderState,
//   Set/GetTextureStageState, SetTexture, DrawPrimitive(VB), DrawIndexedPrimitive(VB), CreateVertexBuffer,
//   Clear, SetViewport, SetTransform, Load, Lock/Unlock, Blt/BltFast, Flip, SetColorKey, GetAttachedSurface,
//   gamma control, clipper.
#include "rt_ddraw.h"
#include "rt_game.h"
#include <math.h>

#define DD_OK 0u
#define E_NOINTERFACE 0x80004002u
#define E_NOTIMPL 0x80004001u
#define DDERR_INVALIDPARAMS 0x80070057u
#define DDERR_OUTOFMEMORY 0x8007000Eu
#define DDERR_NOTFOUND 0x887600FFu
#define DDERR_NOTFLIPPABLE 0x88760246u
#define DDERR_NOCOLORKEY 0x887600D7u
#define DDERR_INVALIDOBJECT 0x88760082u
#define DDERR_CANTCREATEDC 0x88760241u

/* DDSURFACEDESC2 */
#define DDSD_CAPS 0x1u
#define DDSD_HEIGHT 0x2u
#define DDSD_WIDTH 0x4u
#define DDSD_PITCH 0x8u
#define DDSD_BACKBUFFERCOUNT 0x20u
#define DDSD_LPSURFACE 0x800u
#define DDSD_PIXELFORMAT 0x1000u
#define DDSD_CKSRCBLT 0x10000u
#define DDSD_MIPMAPCOUNT 0x20000u
#define DDSD_REFRESHRATE 0x40000u
/* DDSCAPS */
#define DDSCAPS_BACKBUFFER 0x4u
#define DDSCAPS_COMPLEX 0x8u
#define DDSCAPS_FLIP 0x10u
#define DDSCAPS_FRONTBUFFER 0x20u
#define DDSCAPS_PRIMARYSURFACE 0x200u
#define DDSCAPS_SYSTEMMEMORY 0x800u
#define DDSCAPS_TEXTURE 0x1000u
#define DDSCAPS_3DDEVICE 0x2000u
#define DDSCAPS_VIDEOMEMORY 0x4000u
#define DDSCAPS_ZBUFFER 0x20000u
#define DDSCAPS_MIPMAP 0x400000u
#define DDSCAPS_LOCALVIDMEM 0x10000000u
#define DDSCAPS2_MIPMAPSUBLEVEL 0x10000u
/* Blt */
#define DDBLT_COLORFILL 0x400u
#define DDBLT_KEYSRC 0x8000u
#define DDBLT_KEYSRCOVERRIDE 0x10000u
#define DDBLT_DEPTHFILL 0x2000000u
#define DDBLTFAST_SRCCOLORKEY 0x1u
#define DDCKEY_SRCBLT 0x8u

typedef struct { uint8_t b[16]; } Guid;
#define GUID_(d1, d2, d3, b0, b1, b2, b3, b4, b5, b6, b7) { { (d1) & 255, ((d1) >> 8) & 255, ((d1) >> 16) & 255, ((uint32_t)(d1) >> 24) & 255, \
    (d2) & 255, ((d2) >> 8) & 255, (d3) & 255, ((d3) >> 8) & 255, b0, b1, b2, b3, b4, b5, b6, b7 } }
static const Guid IID_D3D7  = GUID_(0xf5049e77u, 0x4861, 0x11d2, 0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8);
static const Guid IID_Gamma = GUID_(0x69C11C3Eu, 0xB46B, 0x11D1, 0xAD, 0x7A, 0x00, 0xC0, 0x4F, 0xC2, 0x9B, 0x4E);
static const Guid IID_HAL   = GUID_(0x84E63dE0u, 0x46AA, 0x11CF, 0x81, 0x6F, 0x00, 0x00, 0xC0, 0x20, 0x15, 0x6E);
static int guid_at(uint32_t a, const Guid* g) { return a && !memcmp(g_mem + a, g->b, 16); }

Surf g_surf[MAX_SURF];
D3DState g_d3d;

enum { K_DD = 0x44440001, K_D3D, K_DEV, K_SURF, K_VB, K_CLIP, K_GAMMA };
#define O_VT 0
#define O_KIND 4
#define O_IDX 8
static uint32_t g_vt_dd, g_vt_d3d, g_vt_dev, g_vt_surf, g_vt_vb, g_vt_clip, g_vt_gamma;
static uint32_t g_dd, g_d3d_obj, g_dev, g_scratch, g_strs;
static uint32_t g_disp_w = 640, g_disp_h = 480, g_disp_bits = 32;
static uint16_t g_gamma[3][256]; static int g_gamma_set;
static int g_log;

#define A(i) IARG(c, (i))
#define THIS A(0)

static uint32_t new_obj(uint32_t vt, uint32_t kind, uint32_t idx)
{
    uint32_t o = rt_malloc(16); memset(g_mem + o, 0, 16);
    ST32(o + O_VT, vt); ST32(o + O_KIND, kind); ST32(o + O_IDX, idx);
    return o;
}
static int surf_of(uint32_t obj)            /* surface index of a guest object, -1 if not a live surface */
{
    if (!obj || LD32(obj + O_KIND) != K_SURF) return -1;
    uint32_t i = LD32(obj + O_IDX);
    return i < MAX_SURF && g_surf[i].used && g_surf[i].obj == obj ? (int)i : -1;
}

/* ---------------- pixel formats ---------------- */
static void pf_finish(PixFmt* p)
{
    for (int i = 0; i < 4; ++i) {
        uint32_t m = p->m[i], s = 0, n = 0;
        if (m) { while (!(m & 1u)) { m >>= 1; ++s; } while (m & 1u) { m >>= 1; ++n; } }
        p->sh[i] = (uint8_t)s; p->nb[i] = (uint8_t)n;
    }
}
static PixFmt pf_rgb(uint32_t bits, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    PixFmt p; memset(&p, 0, sizeof p);
    p.flags = DDPF_RGB | (a ? DDPF_ALPHAPIXELS : 0u); p.bits = bits; p.m[0] = r; p.m[1] = g; p.m[2] = b; p.m[3] = a;
    pf_finish(&p); return p;
}
static PixFmt pf_display(void) { return g_disp_bits == 16 ? pf_rgb(16, 0xF800, 0x07E0, 0x001F, 0) : pf_rgb(32, 0xFF0000, 0xFF00, 0xFF, 0); }
static PixFmt pf_read(uint32_t a)            /* DDPIXELFORMAT */
{
    PixFmt p; memset(&p, 0, sizeof p);
    p.flags = LD32(a + 4); p.bits = LD32(a + 12);
    if (p.flags & DDPF_FOURCC) { p.fourcc = LD32(a + 8); p.bits = 0; return p; }
    if (p.flags & DDPF_ZBUFFER) p.m[0] = LD32(a + 20);
    else { p.m[0] = LD32(a + 16); p.m[1] = LD32(a + 20); p.m[2] = LD32(a + 24); p.m[3] = (p.flags & DDPF_ALPHAPIXELS) ? LD32(a + 28) : 0; }
    pf_finish(&p); return p;
}
static void pf_write(uint32_t a, const PixFmt* p)
{
    memset(g_mem + a, 0, 32); ST32(a, 32); ST32(a + 4, p->flags); ST32(a + 12, p->bits);
    if (p->flags & DDPF_FOURCC) { ST32(a + 8, p->fourcc); return; }
    if (p->flags & DDPF_ZBUFFER) ST32(a + 20, p->m[0]);
    else { ST32(a + 16, p->m[0]); ST32(a + 20, p->m[1]); ST32(a + 24, p->m[2]); ST32(a + 28, p->m[3]); }
}

/* ---------------- surfaces ---------------- */
static int surf_new(uint32_t w, uint32_t h, const PixFmt* pf, uint32_t caps, uint32_t caps2)
{
    static int hint = 1;
    int i = -1;
    for (int k = 0; k < MAX_SURF - 1; ++k) { int j = 1 + (hint - 1 + k) % (MAX_SURF - 1); if (!g_surf[j].used) { i = j; break; } }
    if (i < 0) { fprintf(stderr, "[ddraw] out of surface slots\n"); return -1; }
    hint = i + 1;
    if (!w) w = 1;
    if (!h) h = 1;
    Surf* s = &g_surf[i]; memset(s, 0, sizeof *s);
    s->w = w; s->h = h; s->pf = *pf; s->bpp = (pf->bits + 7u) / 8u; if (!s->bpp) s->bpp = 1;
    s->pitch = (w * s->bpp + 3u) & ~3u;
    uint32_t bytes = s->pitch * h;
    if (pf->fourcc) { s->bpp = 4; s->pitch = rr_dxt_size(pf->fourcc, w, h); bytes = s->pitch; }   /* DXT: pitch = linear size */
    s->mem = rt_malloc(bytes);
    if (!s->mem) { fprintf(stderr, "[ddraw] out of guest memory for a %ux%u surface\n", w, h); return -1; }
    memset(g_mem + s->mem, 0, bytes);
    if (pf->flags & DDPF_ZBUFFER) { s->depth = (float*)malloc(sizeof(float) * w * h); for (uint32_t k = 0; k < w * h; ++k) s->depth[k] = 1.0f; }
    s->caps = caps; s->caps2 = caps2; s->next = s->zbuf = s->root = -1; s->ref = 1; s->used = 1;
    s->obj = new_obj(g_vt_surf, K_SURF, (uint32_t)i);
    return i;
}
static void surf_destroy(int i)
{
    rr_flush(); rr_finish();                     /* its texels and pixels are freed below */
    rr_surf_written(i);                          /* a GPU backend drops what it holds for this index */
    Surf* s = &g_surf[i];
    if (!s->used) return;
    int nx = s->next;
    s->used = 0;
    if (s->mem) rt_free(s->mem);
    free(s->depth); free(s->argb);
    ST32(s->obj + O_KIND, 0);                    /* stale pointers to it are now rejected */
    rt_free(s->obj);
    for (int k = 0; k < 8; ++k) if (g_d3d.tex[k] == i) g_d3d.tex[k] = -1;
    if (nx > 0 && g_surf[nx].used && g_surf[nx].root >= 0) surf_destroy(nx);   /* its implicit chain goes with it */
}
static void surf_dirty(int i) { if (i > 0) { g_surf[i].argb_valid = 0; rr_surf_written(i); } }

static void desc_write(uint32_t d, int i, uint32_t lp)
{
    const Surf* s = &g_surf[i];
    memset(g_mem + d, 0, 124);
    uint32_t fl = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | (s->pf.fourcc ? 0x80000u /* DDSD_LINEARSIZE */ : DDSD_PITCH) | DDSD_PIXELFORMAT;
    ST32(d, 124); ST32(d + 8, s->h); ST32(d + 12, s->w); ST32(d + 16, s->pitch);
    if (s->caps & DDSCAPS_MIPMAP) { uint32_t n = 0; for (int k = i; k > 0; k = g_surf[k].next) ++n; ST32(d + 24, n); fl |= DDSD_MIPMAPCOUNT; }
    if (s->has_ck) { ST32(d + 64, s->ck); ST32(d + 68, s->ck); fl |= DDSD_CKSRCBLT; }
    if (lp) { ST32(d + 36, lp); fl |= DDSD_LPSURFACE; }
    pf_write(d + 72, &s->pf);
    ST32(d + 104, s->caps); ST32(d + 108, s->caps2);
    ST32(d + 4, fl);
}

/* ---------------- presenting ---------------- */
static uint32_t* g_present; static uint32_t g_present_n;
static void present(int i, int x0, int y0, int x1, int y1)
{
    const Surf* s = &g_surf[i];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)s->w || x1 <= x0) x1 = (int)s->w;
    if (y1 > (int)s->h || y1 <= y0) y1 = (int)s->h;
    uint32_t w = (uint32_t)(x1 - x0), h = (uint32_t)(y1 - y0);
    if (rr_present(i, x0, y0, x1, y1)) {          /* a GPU backend showed it itself: only the frame bookkeeping here */
        rr_stat_tris = rr_stat_pixels = 0; rr_frame++;
        rt_render_frame(NULL, w, h, w);
        return;
    }
    if (g_present_n < w * h) { free(g_present); g_present = (uint32_t*)malloc(4u * w * h); g_present_n = w * h; }
    int fast = s->pf.bits == 32 && s->pf.m[0] == 0xFF0000u && s->pf.m[1] == 0xFF00u && s->pf.m[2] == 0xFFu;
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t* o = g_present + y * w;
        if (fast) memcpy(o, g_mem + s->mem + (uint32_t)(y0 + (int)y) * s->pitch + 4u * (uint32_t)x0, 4u * w);
        else for (uint32_t x = 0; x < w; ++x) o[x] = rr_unpack(&s->pf, rr_load_pixel(s, (uint32_t)x0 + x, (uint32_t)y0 + y));
        if (g_gamma_set) for (uint32_t x = 0; x < w; ++x) {
            uint32_t p = o[x];
            o[x] = ((uint32_t)(g_gamma[0][(p >> 16) & 255] >> 8) << 16) | ((uint32_t)(g_gamma[1][(p >> 8) & 255] >> 8) << 8) | (uint32_t)(g_gamma[2][p & 255] >> 8);
        }
    }
    if (g_log) fprintf(stderr, "[ddraw] present %ux%u: %u triangles, %u pixels\n", w, h, rr_stat_tris, rr_stat_pixels);
    rr_stat_tris = rr_stat_pixels = 0; rr_frame++;
    rt_render_frame(g_present, w, h, w);
}

/* ---------------- blits ---------------- */
static void rect_of(uint32_t r, const Surf* s, int* x0, int* y0, int* x1, int* y1)
{
    if (!r) { *x0 = 0; *y0 = 0; *x1 = (int)s->w; *y1 = (int)s->h; return; }
    *x0 = (int)LD32(r); *y0 = (int)LD32(r + 4); *x1 = (int)LD32(r + 8); *y1 = (int)LD32(r + 12);
}
/* colour keys compare the colour bits only (alpha ignored, as drivers do) */
uint32_t rr_key_mask(const Surf* s) { uint32_t m = s->pf.m[0] | s->pf.m[1] | s->pf.m[2]; return m ? m : s->bpp >= 4 ? 0xFFFFFFFFu : (1u << (8u * s->bpp)) - 1u; }
static uint32_t raw_mask(const Surf* s) { return rr_key_mask(s); }
/* blits with a DXT surface: DXT to the same DXT format copies whole 4x4 blocks; DXT to RGB decompresses (what the engine
   relies on when the device has no DXT support); RGB to DXT is not supported */
static void blit_dxt(Surf* d, int dx0, int dy0, const Surf* s, int sx0, int sy0, int sx1, int sy1, int dw, int dh)
{
    int sw = sx1 - sx0, sh = sy1 - sy0;
    if (d->pf.fourcc) {
        if (d->pf.fourcc != s->pf.fourcc || sw != dw || sh != dh) return;
        uint32_t bs = rr_dxt_size(s->pf.fourcc, 4, 4), sbw = (s->w + 3u) / 4u, dbw = (d->w + 3u) / 4u, dbh = (d->h + 3u) / 4u, sbh = (s->h + 3u) / 4u;
        for (int by = 0; by < (dh + 3) / 4; ++by) for (int bx = 0; bx < (dw + 3) / 4; ++bx) {
            uint32_t tx = (uint32_t)(dx0 / 4 + bx), ty = (uint32_t)(dy0 / 4 + by), fx = (uint32_t)(sx0 / 4 + bx), fy = (uint32_t)(sy0 / 4 + by);
            if (tx >= dbw || ty >= dbh || fx >= sbw || fy >= sbh) continue;
            memcpy(g_mem + d->mem + (ty * dbw + tx) * bs, g_mem + s->mem + (fy * sbw + fx) * bs, bs);
        }
        return;
    }
    const uint32_t* a = rr_texture((int)(s - g_surf));
    for (int y = 0; y < dh; ++y) {
        int ty = dy0 + y, fy = sy0 + (int)((int64_t)y * sh / dh); if (ty < 0 || ty >= (int)d->h || fy < 0 || fy >= (int)s->h) continue;
        for (int x = 0; x < dw; ++x) {
            int tx = dx0 + x, fx = sx0 + (int)((int64_t)x * sw / dw); if (tx < 0 || tx >= (int)d->w || fx < 0 || fx >= (int)s->w) continue;
            rr_store_pixel(d, (uint32_t)tx, (uint32_t)ty, rr_pack(&d->pf, a[(uint32_t)fy * s->w + (uint32_t)fx]));
        }
    }
}
/* A picture copied onto a screen whose newest image is on the GPU (or recorded): record it as a textured quad, so that the
   screen does not have to come back to the CPU. 0: not possible, copy the pixels. */
static int blit_overlay(int di, int dx0, int dy0, int dw, int dh, int si, int sx0, int sy0, int sw, int sh, int keyed, uint32_t key)
{
    static int off = -1; if (off < 0) off = getenv("AVP2_NOOVERLAY") != NULL;
    const Surf* d = &g_surf[di]; const Surf* s = &g_surf[si];
    if (off || di == si || d->bpp != 4 || d->depth || d->pf.fourcc || s->depth || !rr_on_gpu(di) || rr_on_gpu(si)) return 0;
    int x0 = dx0 < 0 ? 0 : dx0, y0 = dy0 < 0 ? 0 : dy0, x1 = dx0 + dw > (int)d->w ? (int)d->w : dx0 + dw, y1 = dy0 + dh > (int)d->h ? (int)d->h : dy0 + dh;
    if (x0 >= x1 || y0 >= y1) return 1;                     /* nothing of it is on the screen */
    const uint32_t* a = s->pf.fourcc ? rr_texture(si) : NULL; uint32_t km = raw_mask(s); key &= km;
    int w = x1 - x0, h = y1 - y0; uint32_t* o = (uint32_t*)malloc(4u * (size_t)w * (size_t)h); if (!o) return 0;
    for (int y = 0; y < h; ++y) {
        int fy = sy0 + (int)((int64_t)(y0 + y - dy0) * sh / dh);
        for (int x = 0; x < w; ++x) {
            int fx = sx0 + (int)((int64_t)(x0 + x - dx0) * sw / dw); uint32_t* q = &o[y * w + x]; *q = 0;
            if (fx < 0 || fy < 0 || fx >= (int)s->w || fy >= (int)s->h) continue;
            if (a) { *q = a[(uint32_t)fy * s->w + (uint32_t)fx] | 0xFF000000u; continue; }
            uint32_t p = rr_load_pixel(s, (uint32_t)fx, (uint32_t)fy);
            if (!keyed || (p & km) != key) *q = rr_unpack(&s->pf, p) | 0xFF000000u;
        }
    }
    rr_overlay(di, x0, y0, w, h, o); return 1;
}
static void blit(int di, int dx0, int dy0, int dx1, int dy1, int si, int sx0, int sy0, int sx1, int sy1, int keyed, uint32_t key)
{
    Surf* d = &g_surf[di]; const Surf* s = &g_surf[si];
    int dw = dx1 - dx0, dh = dy1 - dy0, sw = sx1 - sx0, sh = sy1 - sy0;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    if (blit_overlay(di, dx0, dy0, dw, dh, si, sx0, sy0, sw, sh, keyed, key)) return;
    rr_flush_surf(di); rr_flush_surf(si);
    if (s->pf.fourcc || d->pf.fourcc) { blit_dxt(d, dx0, dy0, s, sx0, sy0, sx1, sy1, dw, dh); surf_dirty(di); return; }
    int same = s->pf.bits == d->pf.bits && !memcmp(s->pf.m, d->pf.m, sizeof s->pf.m);
    uint32_t km = raw_mask(s); key &= km;
    for (int y = 0; y < dh; ++y) {
        int ty = dy0 + y; if (ty < 0 || ty >= (int)d->h) continue;
        int fy = sy0 + (int)((int64_t)y * sh / dh); if (fy < 0 || fy >= (int)s->h) continue;
        if (same && !keyed && sw == dw && dx0 >= 0 && dx1 <= (int)d->w && sx0 >= 0 && sx1 <= (int)s->w) {
            memmove(g_mem + d->mem + (uint32_t)ty * d->pitch + (uint32_t)dx0 * d->bpp, g_mem + s->mem + (uint32_t)fy * s->pitch + (uint32_t)sx0 * s->bpp, (size_t)dw * d->bpp);
            continue;
        }
        for (int x = 0; x < dw; ++x) {
            int tx = dx0 + x; if (tx < 0 || tx >= (int)d->w) continue;
            int fx = sx0 + (int)((int64_t)x * sw / dw); if (fx < 0 || fx >= (int)s->w) continue;
            uint32_t p = rr_load_pixel(s, (uint32_t)fx, (uint32_t)fy);
            if (keyed && (p & km) == key) continue;
            rr_store_pixel(d, (uint32_t)tx, (uint32_t)ty, same ? p : rr_pack(&d->pf, rr_unpack(&s->pf, p)));
        }
    }
    surf_dirty(di);
}

/* ======================= IDirectDrawSurface7 ======================= */
#define SURF_OR_FAIL int i = surf_of(THIS); if (i < 0) return DDERR_INVALIDOBJECT; Surf* s = &g_surf[i]; (void)s
static uint32_t S_QueryInterface(CPU* c)
{
    SURF_OR_FAIL;
    uint32_t pp = A(2); if (!pp) return DDERR_INVALIDPARAMS;
    if (guid_at(A(1), &IID_Gamma)) { ST32(pp, new_obj(g_vt_gamma, K_GAMMA, 0)); return DD_OK; }
    s->ref++; ST32(pp, THIS); return DD_OK;           /* any IDirectDrawSurface / IDirect3DTexture flavour: this object */
}
static uint32_t S_AddRef(CPU* c) { SURF_OR_FAIL; return (uint32_t)++s->ref; }
static uint32_t S_Release(CPU* c)
{
    SURF_OR_FAIL;
    int32_t r = --s->ref;
    if (r <= 0 && s->root < 0) { if (s->zbuf > 0 && g_surf[s->zbuf].used && --g_surf[s->zbuf].ref <= 0) surf_destroy(s->zbuf); surf_destroy(i); }
    return (uint32_t)(r < 0 ? 0 : r);
}
static uint32_t S_AddAttachedSurface(CPU* c)
{
    SURF_OR_FAIL;
    int z = surf_of(A(1)); if (z < 0) return DDERR_INVALIDPARAMS;
    if (g_surf[z].caps & DDSCAPS_ZBUFFER) { s->zbuf = z; g_surf[z].ref++; return DD_OK; }
    return E_NOTIMPL;
}
static uint32_t S_DeleteAttachedSurface(CPU* c)
{
    SURF_OR_FAIL;
    int z = A(2) ? surf_of(A(2)) : s->zbuf;
    if (z > 0 && z == s->zbuf) { s->zbuf = -1; if (--g_surf[z].ref <= 0) surf_destroy(z); return DD_OK; }
    return DDERR_NOTFOUND;
}
static uint32_t S_Blt(CPU* c)
{
    SURF_OR_FAIL;
    uint32_t dr = A(1), so = A(2), sr = A(3), fl = A(4), fx = A(5);
    int dx0, dy0, dx1, dy1; rect_of(dr, s, &dx0, &dy0, &dx1, &dy1);
    if ((fl & DDBLT_COLORFILL) && !(fl & DDBLT_DEPTHFILL) && rr_colorfill(i, dx0, dy0, dx1, dy1, fx ? LD32(fx + 80) : 0)) return DD_OK;
    if (fl & (DDBLT_DEPTHFILL | DDBLT_COLORFILL)) rr_flush_surf(i);   /* a copy flushes in blit(), if it has to */
    if (fl & DDBLT_DEPTHFILL) {
        if (s->depth && fx) { float v = (float)LD32(fx + 80) / (float)(s->pf.m[0] ? s->pf.m[0] : 0xFFFFu);
            for (int y = dy0 < 0 ? 0 : dy0; y < dy1 && y < (int)s->h; ++y) for (int x = dx0 < 0 ? 0 : dx0; x < dx1 && x < (int)s->w; ++x) s->depth[(uint32_t)y * s->w + (uint32_t)x] = v; }
        surf_dirty(i); return DD_OK;   /* a GPU backend must re-upload the z buffer */
    }
    if (fl & DDBLT_COLORFILL) {
        uint32_t v = fx ? LD32(fx + 80) : 0;
        for (int y = dy0 < 0 ? 0 : dy0; y < dy1 && y < (int)s->h; ++y)
            for (int x = dx0 < 0 ? 0 : dx0; x < dx1 && x < (int)s->w; ++x) rr_store_pixel(s, (uint32_t)x, (uint32_t)y, v);
        surf_dirty(i); return DD_OK;
    }
    int si = surf_of(so); if (si < 0) return DDERR_INVALIDPARAMS;
    int sx0, sy0, sx1, sy1; rect_of(sr, &g_surf[si], &sx0, &sy0, &sx1, &sy1);
    if (s->caps & DDSCAPS_PRIMARYSURFACE) { present(si, sx0, sy0, sx1, sy1); return DD_OK; }   /* windowed SwapBuffers */
    int keyed = 0; uint32_t key = 0;
    if (fl & DDBLT_KEYSRCOVERRIDE) { keyed = 1; key = fx ? LD32(fx + 92) : 0; }
    else if ((fl & DDBLT_KEYSRC) && g_surf[si].has_ck) { keyed = 1; key = g_surf[si].ck; }
    blit(i, dx0, dy0, dx1, dy1, si, sx0, sy0, sx1, sy1, keyed, key);
    return DD_OK;
}
static uint32_t S_BltFast(CPU* c)
{
    SURF_OR_FAIL;
    int x = (int)A(1), y = (int)A(2), si = surf_of(A(3)); uint32_t sr = A(4), fl = A(5);
    if (si < 0) return DDERR_INVALIDPARAMS;
    int sx0, sy0, sx1, sy1; rect_of(sr, &g_surf[si], &sx0, &sy0, &sx1, &sy1);
    int keyed = (fl & DDBLTFAST_SRCCOLORKEY) && g_surf[si].has_ck;
    blit(i, x, y, x + (sx1 - sx0), y + (sy1 - sy0), si, sx0, sy0, sx1, sy1, keyed, g_surf[si].ck);
    return DD_OK;
}
static uint32_t S_EnumAttachedSurfaces(CPU* c)
{
    SURF_OR_FAIL;
    uint32_t ctx = A(1), cb = A(2);
    int list[2] = { s->next, s->zbuf };
    for (int k = 0; k < 2; ++k) {
        int a = list[k]; if (a <= 0 || !g_surf[a].used) continue;
        g_surf[a].ref++;
        desc_write(g_scratch, a, 0);
        uint32_t args[3] = { g_surf[a].obj, g_scratch, ctx };
        if (!rt_guest_call(c, cb, args, 3)) break;
    }
    return DD_OK;
}
static uint32_t S_Flip(CPU* c)
{
    SURF_OR_FAIL;
    if (!(s->caps & DDSCAPS_PRIMARYSURFACE) || s->next <= 0) return DDERR_NOTFLIPPABLE;
    present(s->next, 0, 0, 0, 0);
    return DD_OK;
}
static uint32_t S_GetAttachedSurface(CPU* c)
{
    SURF_OR_FAIL;
    uint32_t caps = A(1) ? LD32(A(1)) : 0, pp = A(2);
    int a = -1;
    if (caps & DDSCAPS_ZBUFFER) a = s->zbuf;
    else if (caps & (DDSCAPS_MIPMAP | DDSCAPS_BACKBUFFER | DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE)) a = s->next;
    if (a <= 0 || !g_surf[a].used) { if (pp) ST32(pp, 0); return DDERR_NOTFOUND; }
    g_surf[a].ref++; ST32(pp, g_surf[a].obj); return DD_OK;
}
static uint32_t S_GetCaps(CPU* c) { SURF_OR_FAIL; uint32_t p = A(1); ST32(p, s->caps); ST32(p + 4, s->caps2); ST32(p + 8, 0); ST32(p + 12, 0); return DD_OK; }
static uint32_t S_GetColorKey(CPU* c)
{
    SURF_OR_FAIL;
    if (!(A(1) & DDCKEY_SRCBLT) || !s->has_ck) return DDERR_NOCOLORKEY;
    ST32(A(2), s->ck); ST32(A(2) + 4, s->ck); return DD_OK;
}
static uint32_t S_GetPixelFormat(CPU* c) { SURF_OR_FAIL; pf_write(A(1), &s->pf); return DD_OK; }
static uint32_t S_GetSurfaceDesc(CPU* c) { SURF_OR_FAIL; desc_write(A(1), i, 0); return DD_OK; }
/* Solid-colour 2D (text, boxes) onto the screen in a 3D frame. The renderer has no call for it, so the engine's
   cis_DrawSurfaceSolidColor (0x0040d4c0) locks the screen and writes the pixels itself; with a GPU backend that means waiting for the
   GPU and copying the whole screen back and up again. It only writes, so while it runs the lock returns a scratch screen filled with
   a marker value, and the pixels it changed are recorded as a textured rectangle instead. AVP2_NOOVERLAY=1: lock the real screen. */
#define OV_MARK 0x5AC3A596u
#define OV_SITE GA_LOCKSCREEN                      /* the Lock call in d3d.ren's LockScreen */
static struct { int armed, surf, x0, y0, x1, y1; uint32_t mem, size; } g_ov;
static RtFn g_solid_fn, g_fill_fn;
static void fill_hook(CPU* c)                    /* cis_FillRect 0x0040ed30 (hDest, pRect or NULL, color): ClearScreen and solid boxes */
{
    uint32_t r = A(1);
    g_ov.x0 = r ? (int)LD32(r) : 0; g_ov.y0 = r ? (int)LD32(r + 4) : 0; g_ov.x1 = r ? (int)LD32(r + 8) : 1 << 20; g_ov.y1 = r ? (int)LD32(r + 12) : 1 << 20;
    g_ov.armed = 1; g_ov.surf = 0;
    g_fill_fn(c);
    g_ov.armed = 0;
}
static void solid_hook(CPU* c)                   /* (hDest, hSrc, pSrcRect, destX, destY, transColor, fillColor) */
{
    uint32_t r = A(2); int x = (int)A(3), y = (int)A(4);
    g_ov.x0 = x; g_ov.y0 = y;
    g_ov.x1 = r ? x + (int)LD32(r + 8) - (int)LD32(r) : 1 << 20; g_ov.y1 = r ? y + (int)LD32(r + 12) - (int)LD32(r + 4) : 1 << 20;
    g_ov.armed = 1; g_ov.surf = 0;
    g_solid_fn(c);
    g_ov.armed = 0;
}
static uint32_t ov_lock(int i)                   /* guest address of the scratch screen, 0: lock normally */
{
    const Surf* s = &g_surf[i];
    if (!g_ov.armed || rt_last_site != OV_SITE || g_ov.surf || s->bpp != 4 || s->depth || !rr_on_gpu(i)) return 0;
    uint32_t n = s->pitch * s->h;
    if (g_ov.size != n) {
        if (g_ov.mem) rt_free(g_ov.mem);
        g_ov.mem = rt_malloc(n); g_ov.size = g_ov.mem ? n : 0; if (!g_ov.mem) return 0;
        for (uint32_t k = 0; k < n; k += 4) ST32(g_ov.mem + k, OV_MARK);
    }
    g_ov.surf = i; return g_ov.mem;
}
static void ov_unlock(int i)
{
    const Surf* s = &g_surf[i]; g_ov.surf = 0;
    int x0 = g_ov.x0 < 0 ? 0 : g_ov.x0, y0 = g_ov.y0 < 0 ? 0 : g_ov.y0, x1 = g_ov.x1 > (int)s->w ? (int)s->w : g_ov.x1, y1 = g_ov.y1 > (int)s->h ? (int)s->h : g_ov.y1;
    int bx0 = x1, by0 = y1, bx1 = x0, by1 = y0;  /* the box of changed pixels */
    for (int y = y0; y < y1; ++y) {
        const uint32_t* p = (const uint32_t*)(g_mem + g_ov.mem + (uint32_t)y * s->pitch);
        for (int x = x0; x < x1; ++x) if (p[x] != OV_MARK) { if (x < bx0) bx0 = x; if (x >= bx1) bx1 = x + 1; if (y < by0) by0 = y; by1 = y + 1; }
    }
    if (bx0 >= bx1 || by0 >= by1) return;
    int w = bx1 - bx0, h = by1 - by0;
    {   /* one colour everywhere: a recorded fill */
        uint32_t first = LD32(g_ov.mem + (uint32_t)by0 * s->pitch + 4u * (uint32_t)bx0); int same = first != OV_MARK;
        for (int y = by0; y < by1 && same; ++y) { const uint32_t* p = (const uint32_t*)(g_mem + g_ov.mem + (uint32_t)y * s->pitch); for (int x = bx0; x < bx1; ++x) if (p[x] != first) { same = 0; break; } }
        if (same && rr_colorfill(i, bx0, by0, bx1, by1, first)) {
            for (int y = by0; y < by1; ++y) { uint32_t* p = (uint32_t*)(g_mem + g_ov.mem + (uint32_t)y * s->pitch); for (int x = bx0; x < bx1; ++x) p[x] = OV_MARK; }
            return;
        }
    }
    uint32_t* o = (uint32_t*)malloc(4u * (size_t)w * (size_t)h);
    for (int y = 0; y < h; ++y) {
        uint32_t* p = (uint32_t*)(g_mem + g_ov.mem + (uint32_t)(by0 + y) * s->pitch) + bx0;
        for (int x = 0; x < w; ++x) { o[y * w + x] = p[x] == OV_MARK ? 0 : rr_unpack(&s->pf, p[x]) | 0xFF000000u; p[x] = OV_MARK; }
    }
    rr_overlay(i, bx0, by0, w, h, o);
}
static uint32_t S_Lock(CPU* c)
{
    SURF_OR_FAIL;
    { uint32_t m = ov_lock(i); if (m) { uint32_t r = A(1), off = 0; if (r) off = LD32(r + 4) * s->pitch + LD32(r) * s->bpp; desc_write(A(2), i, m + off); return DD_OK; } }
    { static int sl = -1, n; if (sl < 0) sl = getenv("AVP2_SYNCLOG") != NULL;   /* who locks the screen through RenderStruct::LockScreen */
      if (sl && rt_last_site == GA_LOCKSCREEN && n++ < 12) { fprintf(stderr, "[sync] LockScreen of surf %d, rect %d,%d-%d,%d\n", i, A(1) ? LD32(A(1)) : 0, A(1) ? LD32(A(1) + 4) : 0, A(1) ? LD32(A(1) + 8) : 0, A(1) ? LD32(A(1) + 12) : 0); rt_backtrace(c); } }
    rr_flush_surf(i);
    uint32_t r = A(1), d = A(2), off = 0;
    if (r) off = LD32(r + 4) * s->pitch + LD32(r) * s->bpp;
    desc_write(d, i, s->mem + off);
    return DD_OK;
}
static uint32_t S_Unlock(CPU* c) { SURF_OR_FAIL; if (g_ov.surf == i) { ov_unlock(i); return DD_OK; } surf_dirty(i); return DD_OK; }
static uint32_t S_SetColorKey(CPU* c)
{
    SURF_OR_FAIL;
    if (!(A(1) & DDCKEY_SRCBLT)) return DD_OK;
    if (!A(2)) s->has_ck = 0; else { s->has_ck = 1; s->ck = LD32(A(2)); }
    surf_dirty(i); return DD_OK;
}
static uint32_t S_GetDDInterface(CPU* c) { ST32(A(1), g_dd); return DD_OK; }
static uint32_t S_GetDC(CPU* c) { (void)c; return DDERR_CANTCREATEDC; }
static uint32_t S_ok(CPU* c) { (void)c; return DD_OK; }
static uint32_t S_notimpl(CPU* c) { (void)c; return E_NOTIMPL; }
static uint32_t S_GetZero(CPU* c) { if (A(1)) ST32(A(1), 0); return DD_OK; }
static uint32_t S_GetPrivateData(CPU* c) { (void)c; return DDERR_NOTFOUND; }
static uint32_t S_SetSurfaceDesc(CPU* c)
{
    SURF_OR_FAIL;
    uint32_t d = A(1);
    if (LD32(d + 4) & DDSD_LPSURFACE) { fprintf(stderr, "[ddraw] SetSurfaceDesc(lpSurface) is not supported\n"); return E_NOTIMPL; }
    return DD_OK;
}

/* ======================= IDirectDraw7 (also serves IDirectDraw / IDirectDraw4: same method order) ======================= */
static uint32_t D_QueryInterface(CPU* c)
{
    uint32_t pp = A(2); if (!pp) return DDERR_INVALIDPARAMS;
    if (guid_at(A(1), &IID_D3D7)) { ST32(pp, g_d3d_obj); return DD_OK; }
    ST32(pp, THIS); return DD_OK;
}
static uint32_t D_AddRef(CPU* c) { (void)c; return 2; }
static uint32_t D_Release(CPU* c) { (void)c; return 1; }
static uint32_t D_CreateClipper(CPU* c) { ST32(A(2), new_obj(g_vt_clip, K_CLIP, 0)); return DD_OK; }
static uint32_t D_CreateSurface(CPU* c)
{
    uint32_t d = A(1), pp = A(2);
    if (!d || !pp) return DDERR_INVALIDPARAMS;
    ST32(pp, 0);
    uint32_t fl = LD32(d + 4), caps = LD32(d + 104), caps2 = LD32(d + 108);
    uint32_t w = (fl & DDSD_WIDTH) ? LD32(d + 12) : 0, h = (fl & DDSD_HEIGHT) ? LD32(d + 8) : 0;
    PixFmt pf = (fl & DDSD_PIXELFORMAT) ? pf_read(d + 72) : pf_display();
    if ((pf.flags & DDPF_PALETTEINDEXED8) || ((pf.flags & DDPF_FOURCC) && !rr_dxt_size(pf.fourcc, 4, 4))) { fprintf(stderr, "[ddraw] CreateSurface: unsupported pixel format flags %x fourcc %08x\n", pf.flags, pf.fourcc); return E_NOTIMPL; }
    int i;
    if (caps & DDSCAPS_PRIMARYSURFACE) {
        PixFmt dp = pf_display();
        i = surf_new(g_disp_w, g_disp_h, &dp, caps | DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM | DDSCAPS_FRONTBUFFER, caps2);
        if (i < 0) return DDERR_OUTOFMEMORY;
        uint32_t nb = (caps & DDSCAPS_FLIP) && (fl & DDSD_BACKBUFFERCOUNT) ? LD32(d + 20) : 0;
        int prev = i;
        for (uint32_t k = 0; k < nb; ++k) {
            int b = surf_new(g_disp_w, g_disp_h, &dp, (k == 0 ? DDSCAPS_BACKBUFFER : 0u) | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM, 0);
            if (b < 0) { surf_destroy(i); return DDERR_OUTOFMEMORY; }
            g_surf[b].root = i; g_surf[prev].next = b; prev = b;
        }
    } else if (caps & DDSCAPS_MIPMAP) {
        uint32_t n = (fl & DDSD_MIPMAPCOUNT) ? LD32(d + 24) : 0;
        if (!n) { n = 1; for (uint32_t a = w, b = h; a > 1 || b > 1; a >>= 1, b >>= 1) ++n; }
        i = surf_new(w, h, &pf, caps, caps2);
        if (i < 0) return DDERR_OUTOFMEMORY;
        int prev = i;
        for (uint32_t k = 1; k < n; ++k) {
            uint32_t lw = w >> k, lh = h >> k;
            int m = surf_new(lw ? lw : 1, lh ? lh : 1, &pf, caps, caps2 | DDSCAPS2_MIPMAPSUBLEVEL);
            if (m < 0) { surf_destroy(i); return DDERR_OUTOFMEMORY; }
            g_surf[m].root = i; g_surf[prev].next = m; prev = m;
        }
    } else {
        if (!w || !h) { w = g_disp_w; h = g_disp_h; }
        i = surf_new(w, h, &pf, caps | ((caps & DDSCAPS_SYSTEMMEMORY) ? 0u : DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM), caps2);
        if (i < 0) return DDERR_OUTOFMEMORY;
    }
    if (fl & DDSD_CKSRCBLT) { g_surf[i].has_ck = 1; g_surf[i].ck = LD32(d + 64); }
    if (g_log) fprintf(stderr, "[ddraw] CreateSurface %ux%u caps %08x bits %u -> #%d\n", g_surf[i].w, g_surf[i].h, caps, g_surf[i].pf.bits, i);
    ST32(pp, g_surf[i].obj);
    return DD_OK;
}
static const uint32_t g_modes[][2] = { { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1152, 864 }, { 1280, 720 }, { 1280, 960 }, { 1280, 1024 }, { 1600, 1200 }, { 1920, 1080 } };   /* 1280x720: Switch output */
static uint32_t D_EnumDisplayModes(CPU* c)
{
    uint32_t ctx = A(3), cb = A(4);
    for (uint32_t m = 0; m < sizeof g_modes / sizeof g_modes[0]; ++m)
        for (uint32_t b = 16; b <= 32; b += 16) {
            uint32_t d = g_scratch; memset(g_mem + d, 0, 124);
            PixFmt p = b == 16 ? pf_rgb(16, 0xF800, 0x07E0, 0x001F, 0) : pf_rgb(32, 0xFF0000, 0xFF00, 0xFF, 0);
            ST32(d, 124); ST32(d + 4, DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE);
            ST32(d + 8, g_modes[m][1]); ST32(d + 12, g_modes[m][0]); ST32(d + 16, g_modes[m][0] * b / 8); ST32(d + 24, 60);
            pf_write(d + 72, &p);
            uint32_t args[2] = { d, ctx };
            if (!rt_guest_call(c, cb, args, 2)) return DD_OK;
        }
    return DD_OK;
}
static uint32_t D_GetCaps(CPU* c)
{
    for (int k = 1; k <= 2; ++k) {
        uint32_t p = A(k); if (!p) continue;
        uint32_t n = LD32(p); if (n < 68 || n > 1024) n = 380;
        memset(g_mem + p, 0, n); ST32(p, n);
        if (k == 1) {
            ST32(p + 4, 0x1u | 0x40u | 0x200u | 0x400000u | 0x4000000u | 0x10000000u);   /* 3D BLT BLTSTRETCH COLORKEY BLTCOLORFILL BLTDEPTHFILL */
            ST32(p + 8, 0x1000u | 0x20000u | 0x80000u);                                     /* WIDESURFACES PRIMARYGAMMA CANRENDERWINDOWED */
            ST32(p + 12, 0x200u);                                                           /* DDCKEYCAPS_SRCBLT */
            ST32(p + 56, 0x400u | 0x200u | 0x100u);                                         /* z: 16, 24, 32 */
            ST32(p + 60, 256u << 20); ST32(p + 64, 256u << 20);
        }
    }
    return DD_OK;
}
static uint32_t D_GetDisplayMode(CPU* c)
{
    uint32_t d = A(1); PixFmt p = pf_display();
    memset(g_mem + d, 0, 124); ST32(d, 124); ST32(d + 4, DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE);
    ST32(d + 8, g_disp_h); ST32(d + 12, g_disp_w); ST32(d + 16, g_disp_w * g_disp_bits / 8); ST32(d + 24, 60); pf_write(d + 72, &p);
    return DD_OK;
}
static uint32_t D_GetFourCCCodes(CPU* c) { if (A(1)) ST32(A(1), 0); return DD_OK; }
static uint32_t D_GetMonitorFrequency(CPU* c) { if (A(1)) ST32(A(1), 60); return DD_OK; }
static uint32_t D_SetDisplayMode(CPU* c)
{
    uint32_t w = A(1), h = A(2), b = A(3);
    if (!w || !h || (b != 16 && b != 32)) return DDERR_INVALIDPARAMS;
    g_disp_w = w; g_disp_h = h; g_disp_bits = b;
    fprintf(stderr, "[ddraw] SetDisplayMode %ux%ux%u\n", w, h, b);
    return DD_OK;
}
static uint32_t D_GetAvailableVidMem(CPU* c) { if (A(2)) ST32(A(2), 256u << 20); if (A(3)) ST32(A(3), 256u << 20); return DD_OK; }
static uint32_t D_GetDeviceIdentifier(CPU* c)
{
    uint32_t p = A(1); memset(g_mem + p, 0, 1072);
    strcpy((char*)g_mem + p, "rt_ddraw"); strcpy((char*)g_mem + p + 512, "Recompiled software Direct3D 7");
    return DD_OK;
}

/* ======================= IDirect3D7 ======================= */
static void devdesc_write(uint32_t d)
{
    memset(g_mem + d, 0, 236);
    ST32(d, 0x1u | 0x40u | 0x100u | 0x200u | 0x400u | 0x800u | 0x2000u | 0x8000u | 0x80000u);   /* FLOATTLVERTEX .. HWRASTERIZATION (no T&L) */
    for (uint32_t pc = d + 4; pc <= d + 60; pc += 56) {          /* line caps, triangle caps (D3DPRIMCAPS) */
        ST32(pc, 56);
        ST32(pc + 4, 0x2u | 0x10u | 0x20u | 0x40u);               /* MiscCaps: MASKZ CULLNONE CULLCW CULLCCW */
        ST32(pc + 8, 0x1u | 0x10u | 0x80u | 0x100u | 0x2000u | 0x4000u | 0x100000u | 0x200000u);   /* RasterCaps: DITHER ZTEST FOGVERTEX FOGTABLE MIPMAPLODBIAS ZBIAS WFOG ZFOG */
        ST32(pc + 12, 0xFFu); ST32(pc + 16, 0x1FFFu); ST32(pc + 20, 0x1FFFu); ST32(pc + 24, 0xFFu);
        ST32(pc + 28, 0x000FFFFFu);                                /* ShadeCaps */
        ST32(pc + 32, 0x1u | 0x2u | 0x4u | 0x8u);                  /* TextureCaps: PERSPECTIVE POW2 ALPHA TRANSPARENCY */
        ST32(pc + 36, 0x3Fu | 0x300u | 0x30000u | 0x3000000u);      /* filter caps */
        ST32(pc + 40, 0xFFu); ST32(pc + 44, 0x1Fu);
    }
    ST32(d + 116, 0x100u | 0x400u);                               /* render bit depths: 32, 16 */
    ST32(d + 120, 0x400u | 0x200u | 0x100u);                      /* z bit depths */
    ST32(d + 124, 1); ST32(d + 128, 1); ST32(d + 132, 2048); ST32(d + 136, 2048);
    ST32(d + 140, 8192); ST32(d + 144, 2048); ST32(d + 148, 1);
    float gb[4] = { -4096.f, -4096.f, 4096.f, 4096.f }; memcpy(g_mem + d + 152, gb, 16);
    ST32(d + 176, 8);                                             /* FVF caps: 8 texture coordinate sets */
    ST32(d + 180, 0x03FFFFFFu);                                   /* texture op caps */
    ST16(d + 184, 8); ST16(d + 186, 2);                           /* blend stages, simultaneous textures */
    float mw = 1e10f; memcpy(g_mem + d + 192, &mw, 4);
    memcpy(g_mem + d + 196, IID_HAL.b, 16);
}
static uint32_t T_QueryInterface(CPU* c) { if (!A(2)) return DDERR_INVALIDPARAMS; ST32(A(2), THIS); return DD_OK; }
static uint32_t T_EnumDevices(CPU* c)
{
    uint32_t cb = A(1), ctx = A(2), dd = g_scratch;
    devdesc_write(dd);
    uint32_t args[4] = { g_strs + 64, g_strs + 128, dd, ctx };
    rt_guest_call(c, cb, args, 4);
    return DD_OK;
}
static void dev_defaults(int target)
{
    memset(&g_d3d, 0, sizeof g_d3d);
    uint32_t* r = g_d3d.rs;
    r[4] = 1; r[7] = target > 0 && g_surf[target].zbuf > 0; r[8] = 3; r[9] = 2; r[14] = 1; r[16] = 1; r[19] = 2; r[20] = 1; r[22] = 3; r[23] = 4;
    r[25] = 8; r[35] = 0; r[60] = 0xFFFFFFFFu; r[136] = 1; r[137] = 1; r[141] = 1;
    float one = 1.f; memcpy(&r[38], &one, 4); memcpy(&r[37], &one, 4);
    for (int s = 0; s < 8; ++s) {
        uint32_t* t = g_d3d.tss[s];
        t[1] = s ? 1u : 4u; t[2] = 2; t[3] = 1; t[4] = s ? 1u : 2u; t[5] = 2; t[6] = 1; t[11] = (uint32_t)s; t[12] = t[13] = t[14] = 1;
        t[16] = 1; t[17] = 1; t[18] = 1; t[21] = 1;
        g_d3d.tex[s] = -1;
    }
    for (int m = 0; m < 4; ++m) for (int k = 0; k < 16; ++k) g_d3d.m[m][k] = (k % 5 == 0) ? 1.f : 0.f;
    g_d3d.target = target;
    g_d3d.vp_w = target > 0 ? (int32_t)g_surf[target].w : 640; g_d3d.vp_h = target > 0 ? (int32_t)g_surf[target].h : 480; g_d3d.vp_maxz = 1.f;
}
static uint32_t T_CreateDevice(CPU* c)
{
    int t = surf_of(A(2)); uint32_t pp = A(3);
    if (t < 0 || !pp) return DDERR_INVALIDPARAMS;
    dev_defaults(t);
    fprintf(stderr, "[ddraw] Direct3D device on a %ux%u %u-bit target (z buffer %s)\n", g_surf[t].w, g_surf[t].h, g_surf[t].pf.bits, g_surf[t].zbuf > 0 ? "yes" : "no");
    ST32(pp, g_dev);
    return DD_OK;
}
#define MAX_VB 512
static struct { int used; uint32_t obj, mem, fvf, n, caps; } g_vb[MAX_VB];
static int vb_of(uint32_t o)
{
    if (!o || LD32(o + O_KIND) != K_VB) return -1;
    uint32_t i = LD32(o + O_IDX); return i < MAX_VB && g_vb[i].used ? (int)i : -1;
}
static uint32_t T_CreateVertexBuffer(CPU* c)
{
    uint32_t d = A(1), pp = A(2);
    int i = -1; for (int k = 1; k < MAX_VB; ++k) if (!g_vb[k].used) { i = k; break; }
    if (i < 0 || !d || !pp) return DDERR_OUTOFMEMORY;
    g_vb[i].caps = LD32(d + 4); g_vb[i].fvf = LD32(d + 8); g_vb[i].n = LD32(d + 12);
    uint32_t sz = rr_fvf_stride(g_vb[i].fvf) * g_vb[i].n;
    g_vb[i].mem = rt_malloc(sz ? sz : 4); if (!g_vb[i].mem) return DDERR_OUTOFMEMORY;
    g_vb[i].obj = new_obj(g_vt_vb, K_VB, (uint32_t)i); g_vb[i].used = 1;
    ST32(pp, g_vb[i].obj);
    return DD_OK;
}
static uint32_t T_EnumZBufferFormats(CPU* c)
{
    uint32_t cb = A(2), ctx = A(3);
    static const uint32_t z[3][2] = { { 16, 0xFFFFu }, { 24, 0xFFFFFFu }, { 32, 0xFFFFFFFFu } };
    for (int k = 0; k < 3; ++k) {
        PixFmt p; memset(&p, 0, sizeof p); p.flags = DDPF_ZBUFFER; p.bits = z[k][0]; p.m[0] = z[k][1];
        if (k == 1) p.bits = 32;                               /* 24-bit z in a 32-bit pixel */
        pf_write(g_scratch, &p); if (k == 1) ST32(g_scratch + 12, 32);
        uint32_t args[2] = { g_scratch, ctx };
        if (!rt_guest_call(c, cb, args, 2)) break;
    }
    return DD_OK;
}

/* ======================= IDirect3DDevice7 ======================= */
static uint32_t V_GetCaps(CPU* c) { devdesc_write(A(1)); return DD_OK; }
static uint32_t V_EnumTextureFormats(CPU* c)
{
    uint32_t cb = A(1), ctx = A(2);
    PixFmt f[7] = { pf_rgb(32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u), pf_rgb(16, 0x7C00, 0x03E0, 0x001F, 0x8000),
                    pf_rgb(16, 0x0F00, 0x00F0, 0x000F, 0xF000), pf_rgb(16, 0xF800, 0x07E0, 0x001F, 0) };
    static const uint32_t cc[3] = { 0x31545844u, 0x33545844u, 0x35545844u };     /* DXT1, DXT3, DXT5: kept compressed in guest memory */
    for (int k = 0; k < 3; ++k) { memset(&f[4 + k], 0, sizeof f[0]); f[4 + k].flags = DDPF_FOURCC; f[4 + k].fourcc = cc[k]; }
    int n = getenv("AVP2_NODXT") ? 4 : 7;
    for (int k = 0; k < n; ++k) {
        pf_write(g_scratch, &f[k]);
        uint32_t args[2] = { g_scratch, ctx };
        if (!rt_guest_call(c, cb, args, 2)) break;
    }
    return DD_OK;
}
static uint32_t V_GetDirect3D(CPU* c) { ST32(A(1), g_d3d_obj); return DD_OK; }
static uint32_t V_SetRenderTarget(CPU* c) { int t = surf_of(A(1)); if (t < 0) return DDERR_INVALIDPARAMS; g_d3d.target = t; return DD_OK; }
static uint32_t V_GetRenderTarget(CPU* c) { int t = g_d3d.target; if (t <= 0 || !g_surf[t].used) return DDERR_NOTFOUND; g_surf[t].ref++; ST32(A(1), g_surf[t].obj); return DD_OK; }
static uint32_t V_Clear(CPU* c) { float z; uint32_t zb = A(5); memcpy(&z, &zb, 4); rr_clear(A(1), A(2), A(3), A(4), z); return DD_OK; }
static uint32_t V_SetTransform(CPU* c) { uint32_t t = A(1); if (t >= 1 && t <= 3) memcpy(g_d3d.m[t], g_mem + A(2), 64); return DD_OK; }
static uint32_t V_GetTransform(CPU* c) { uint32_t t = A(1); if (t >= 1 && t <= 3) memcpy(g_mem + A(2), g_d3d.m[t], 64); else memcpy(g_mem + A(2), g_d3d.m[0], 64); return DD_OK; }
static uint32_t V_MultiplyTransform(CPU* c)
{
    uint32_t t = A(1); if (t < 1 || t > 3) return DD_OK;
    float a[16], r[16]; memcpy(a, g_mem + A(2), 64);
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) { float v = 0; for (int k = 0; k < 4; ++k) v += a[i * 4 + k] * g_d3d.m[t][k * 4 + j]; r[i * 4 + j] = v; }
    memcpy(g_d3d.m[t], r, 64); return DD_OK;
}
static uint32_t V_SetViewport(CPU* c)
{
    uint32_t v = A(1);
    g_d3d.vp_x = (int32_t)LD32(v); g_d3d.vp_y = (int32_t)LD32(v + 4); g_d3d.vp_w = (int32_t)LD32(v + 8); g_d3d.vp_h = (int32_t)LD32(v + 12);
    memcpy(&g_d3d.vp_minz, g_mem + v + 16, 4); memcpy(&g_d3d.vp_maxz, g_mem + v + 20, 4);
    return DD_OK;
}
static uint32_t V_GetViewport(CPU* c)
{
    uint32_t v = A(1);
    ST32(v, (uint32_t)g_d3d.vp_x); ST32(v + 4, (uint32_t)g_d3d.vp_y); ST32(v + 8, (uint32_t)g_d3d.vp_w); ST32(v + 12, (uint32_t)g_d3d.vp_h);
    memcpy(g_mem + v + 16, &g_d3d.vp_minz, 4); memcpy(g_mem + v + 20, &g_d3d.vp_maxz, 4);
    return DD_OK;
}
static uint32_t V_SetRenderState(CPU* c) { uint32_t s = A(1); if (s < 256) g_d3d.rs[s] = A(2); return DD_OK; }
static uint32_t V_GetRenderState(CPU* c) { uint32_t s = A(1); ST32(A(2), s < 256 ? g_d3d.rs[s] : 0); return DD_OK; }
static uint32_t V_DrawPrimitive(CPU* c) { rr_draw(A(1), A(2), A(3), A(4), 0, 0); return DD_OK; }
static uint32_t V_DrawIndexedPrimitive(CPU* c) { rr_draw(A(1), A(2), A(3), A(4), A(5), A(6)); return DD_OK; }
static uint32_t V_DrawPrimitiveVB(CPU* c)
{
    int v = vb_of(A(2)); if (v < 0) return DDERR_INVALIDPARAMS;
    rr_draw(A(1), g_vb[v].fvf, g_vb[v].mem + A(3) * rr_fvf_stride(g_vb[v].fvf), A(4), 0, 0); return DD_OK;
}
static uint32_t V_DrawIndexedPrimitiveVB(CPU* c)
{
    int v = vb_of(A(2)); if (v < 0) return DDERR_INVALIDPARAMS;
    rr_draw(A(1), g_vb[v].fvf, g_vb[v].mem + A(3) * rr_fvf_stride(g_vb[v].fvf), A(4), A(5), A(6)); return DD_OK;
}
static uint32_t V_GetTexture(CPU* c)
{
    uint32_t st = A(1); int t = st < 8 ? g_d3d.tex[st] : -1;
    if (t > 0 && g_surf[t].used) { g_surf[t].ref++; ST32(A(2), g_surf[t].obj); } else ST32(A(2), 0);
    return DD_OK;
}
static uint32_t V_SetTexture(CPU* c) { uint32_t st = A(1); if (st < 8) g_d3d.tex[st] = A(2) ? surf_of(A(2)) : -1; return DD_OK; }
static uint32_t V_GetTextureStageState(CPU* c) { uint32_t s = A(1), t = A(2); ST32(A(3), s < 8 && t < 32 ? g_d3d.tss[s][t] : 0); return DD_OK; }
static uint32_t V_SetTextureStageState(CPU* c)
{
    uint32_t s = A(1), t = A(2), v = A(3);
    if (s < 8 && t < 32) { g_d3d.tss[s][t] = v; if (t == 12) g_d3d.tss[s][13] = g_d3d.tss[s][14] = v; }
    return DD_OK;
}
static uint32_t V_ValidateDevice(CPU* c) { if (A(1)) ST32(A(1), 1); return DD_OK; }
static uint32_t V_Load(CPU* c)
{
    int d = surf_of(A(1)), s = surf_of(A(3)); uint32_t pt = A(2), r = A(4);
    if (d < 0 || s < 0) return DDERR_INVALIDPARAMS;
    int x0, y0, x1, y1; rect_of(r, &g_surf[s], &x0, &y0, &x1, &y1);
    int px = pt ? (int)LD32(pt) : x0, py = pt ? (int)LD32(pt + 4) : y0;
    for (int lvl = 0; d > 0 && s > 0; ++lvl, d = g_surf[d].next, s = g_surf[s].next) {
        int a0 = x0 >> lvl, b0 = y0 >> lvl, a1 = x1 >> lvl, b1 = y1 >> lvl, qx = px >> lvl, qy = py >> lvl;
        if (a1 <= a0) a1 = a0 + 1;
        if (b1 <= b0) b1 = b0 + 1;
        blit(d, qx, qy, qx + (a1 - a0), qy + (b1 - b0), s, a0, b0, a1, b1, 0, 0);
        if (!(g_surf[d].caps & DDSCAPS_MIPMAP)) break;
    }
    return DD_OK;
}
static uint32_t V_GetInfo(CPU* c) { (void)c; return 1; }      /* S_FALSE: no information */
static uint32_t V_GetLightEnable(CPU* c) { if (A(2)) ST32(A(2), 0); return DD_OK; }

/* ======================= IDirect3DVertexBuffer7 ======================= */
static uint32_t B_Release(CPU* c)
{
    int v = vb_of(THIS); if (v < 0) return 0;
    rt_free(g_vb[v].mem); ST32(g_vb[v].obj + O_KIND, 0); rt_free(g_vb[v].obj); g_vb[v].used = 0;
    return 0;
}
static uint32_t B_Lock(CPU* c)
{
    int v = vb_of(THIS); if (v < 0) return DDERR_INVALIDOBJECT;
    ST32(A(2), g_vb[v].mem); if (A(3)) ST32(A(3), rr_fvf_stride(g_vb[v].fvf) * g_vb[v].n);
    return DD_OK;
}
static uint32_t B_GetDesc(CPU* c)
{
    int v = vb_of(THIS); if (v < 0) return DDERR_INVALIDOBJECT;
    uint32_t d = A(1); ST32(d + 4, g_vb[v].caps); ST32(d + 8, g_vb[v].fvf); ST32(d + 12, g_vb[v].n); return DD_OK;
}

/* ======================= clipper, gamma ======================= */
static uint32_t C_GetHWnd(CPU* c) { if (A(1)) ST32(A(1), 0); return DD_OK; }
static uint32_t G_GetGammaRamp(CPU* c)
{
    uint32_t r = A(2);
    for (int k = 0; k < 3; ++k) for (int i = 0; i < 256; ++i) ST16(r + 512u * (uint32_t)k + 2u * (uint32_t)i, g_gamma_set ? g_gamma[k][i] : (uint16_t)(i * 257));
    return DD_OK;
}
static uint32_t G_SetGammaRamp(CPU* c)
{
    uint32_t r = A(2); int ident = 1;
    for (int k = 0; k < 3; ++k) for (int i = 0; i < 256; ++i) { g_gamma[k][i] = LD16(r + 512u * (uint32_t)k + 2u * (uint32_t)i); if ((g_gamma[k][i] >> 8) != i) ident = 0; }
    g_gamma_set = !ident;
    return DD_OK;
}
static uint32_t X_AddRef(CPU* c) { (void)c; return 1; }
static uint32_t X_Release(CPU* c) { (void)c; return 0; }

/* ======================= vtables ======================= */
typedef struct { const char* name; RtImpFn fn; uint32_t pop; } Method;
static const Method m_dd[] = {
    { "IDirectDraw7::QueryInterface", D_QueryInterface, 12 }, { "IDirectDraw7::AddRef", D_AddRef, 4 }, { "IDirectDraw7::Release", D_Release, 4 },
    { "IDirectDraw7::Compact", S_ok, 4 }, { "IDirectDraw7::CreateClipper", D_CreateClipper, 16 }, { "IDirectDraw7::CreatePalette", S_notimpl, 20 },
    { "IDirectDraw7::CreateSurface", D_CreateSurface, 16 }, { "IDirectDraw7::DuplicateSurface", S_notimpl, 12 },
    { "IDirectDraw7::EnumDisplayModes", D_EnumDisplayModes, 20 }, { "IDirectDraw7::EnumSurfaces", S_ok, 20 },
    { "IDirectDraw7::FlipToGDISurface", S_ok, 4 }, { "IDirectDraw7::GetCaps", D_GetCaps, 12 }, { "IDirectDraw7::GetDisplayMode", D_GetDisplayMode, 8 },
    { "IDirectDraw7::GetFourCCCodes", D_GetFourCCCodes, 12 }, { "IDirectDraw7::GetGDISurface", S_notimpl, 8 },
    { "IDirectDraw7::GetMonitorFrequency", D_GetMonitorFrequency, 8 }, { "IDirectDraw7::GetScanLine", S_GetZero, 8 },
    { "IDirectDraw7::GetVerticalBlankStatus", S_GetZero, 8 }, { "IDirectDraw7::Initialize", S_ok, 8 }, { "IDirectDraw7::RestoreDisplayMode", S_ok, 4 },
    { "IDirectDraw7::SetCooperativeLevel", S_ok, 12 }, { "IDirectDraw7::SetDisplayMode", D_SetDisplayMode, 24 },
    { "IDirectDraw7::WaitForVerticalBlank", S_ok, 12 }, { "IDirectDraw7::GetAvailableVidMem", D_GetAvailableVidMem, 16 },
    { "IDirectDraw7::GetSurfaceFromDC", S_notimpl, 12 }, { "IDirectDraw7::RestoreAllSurfaces", S_ok, 4 }, { "IDirectDraw7::TestCooperativeLevel", S_ok, 4 },
    { "IDirectDraw7::GetDeviceIdentifier", D_GetDeviceIdentifier, 12 }, { "IDirectDraw7::StartModeTest", S_notimpl, 16 },
    { "IDirectDraw7::EvaluateMode", S_notimpl, 12 },
};
static const Method m_surf[] = {
    { "IDirectDrawSurface7::QueryInterface", S_QueryInterface, 12 }, { "IDirectDrawSurface7::AddRef", S_AddRef, 4 },
    { "IDirectDrawSurface7::Release", S_Release, 4 }, { "IDirectDrawSurface7::AddAttachedSurface", S_AddAttachedSurface, 8 },
    { "IDirectDrawSurface7::AddOverlayDirtyRect", S_ok, 8 }, { "IDirectDrawSurface7::Blt", S_Blt, 24 },
    { "IDirectDrawSurface7::BltBatch", S_notimpl, 16 }, { "IDirectDrawSurface7::BltFast", S_BltFast, 24 },
    { "IDirectDrawSurface7::DeleteAttachedSurface", S_DeleteAttachedSurface, 12 }, { "IDirectDrawSurface7::EnumAttachedSurfaces", S_EnumAttachedSurfaces, 12 },
    { "IDirectDrawSurface7::EnumOverlayZOrders", S_ok, 16 }, { "IDirectDrawSurface7::Flip", S_Flip, 12 },
    { "IDirectDrawSurface7::GetAttachedSurface", S_GetAttachedSurface, 12 }, { "IDirectDrawSurface7::GetBltStatus", S_ok, 8 },
    { "IDirectDrawSurface7::GetCaps", S_GetCaps, 8 }, { "IDirectDrawSurface7::GetClipper", S_notimpl, 8 },
    { "IDirectDrawSurface7::GetColorKey", S_GetColorKey, 12 }, { "IDirectDrawSurface7::GetDC", S_GetDC, 8 },
    { "IDirectDrawSurface7::GetFlipStatus", S_ok, 8 }, { "IDirectDrawSurface7::GetOverlayPosition", S_notimpl, 12 },
    { "IDirectDrawSurface7::GetPalette", S_notimpl, 8 }, { "IDirectDrawSurface7::GetPixelFormat", S_GetPixelFormat, 8 },
    { "IDirectDrawSurface7::GetSurfaceDesc", S_GetSurfaceDesc, 8 }, { "IDirectDrawSurface7::Initialize", S_ok, 12 },
    { "IDirectDrawSurface7::IsLost", S_ok, 4 }, { "IDirectDrawSurface7::Lock", S_Lock, 20 },
    { "IDirectDrawSurface7::ReleaseDC", S_ok, 8 }, { "IDirectDrawSurface7::Restore", S_ok, 4 },
    { "IDirectDrawSurface7::SetClipper", S_ok, 8 }, { "IDirectDrawSurface7::SetColorKey", S_SetColorKey, 12 },
    { "IDirectDrawSurface7::SetOverlayPosition", S_notimpl, 12 }, { "IDirectDrawSurface7::SetPalette", S_notimpl, 8 },
    { "IDirectDrawSurface7::Unlock", S_Unlock, 8 }, { "IDirectDrawSurface7::UpdateOverlay", S_notimpl, 24 },
    { "IDirectDrawSurface7::UpdateOverlayDisplay", S_notimpl, 8 }, { "IDirectDrawSurface7::UpdateOverlayZOrder", S_notimpl, 12 },
    { "IDirectDrawSurface7::GetDDInterface", S_GetDDInterface, 8 }, { "IDirectDrawSurface7::PageLock", S_ok, 8 },
    { "IDirectDrawSurface7::PageUnlock", S_ok, 8 }, { "IDirectDrawSurface7::SetSurfaceDesc", S_SetSurfaceDesc, 12 },
    { "IDirectDrawSurface7::SetPrivateData", S_ok, 20 }, { "IDirectDrawSurface7::GetPrivateData", S_GetPrivateData, 16 },
    { "IDirectDrawSurface7::FreePrivateData", S_ok, 8 }, { "IDirectDrawSurface7::GetUniquenessValue", S_GetZero, 8 },
    { "IDirectDrawSurface7::ChangeUniquenessValue", S_ok, 4 }, { "IDirectDrawSurface7::SetPriority", S_ok, 8 },
    { "IDirectDrawSurface7::GetPriority", S_GetZero, 8 }, { "IDirectDrawSurface7::SetLOD", S_ok, 8 }, { "IDirectDrawSurface7::GetLOD", S_GetZero, 8 },
};
static const Method m_d3d[] = {
    { "IDirect3D7::QueryInterface", T_QueryInterface, 12 }, { "IDirect3D7::AddRef", D_AddRef, 4 }, { "IDirect3D7::Release", D_Release, 4 },
    { "IDirect3D7::EnumDevices", T_EnumDevices, 12 }, { "IDirect3D7::CreateDevice", T_CreateDevice, 16 },
    { "IDirect3D7::CreateVertexBuffer", T_CreateVertexBuffer, 16 }, { "IDirect3D7::EnumZBufferFormats", T_EnumZBufferFormats, 16 },
    { "IDirect3D7::EvictManagedTextures", S_ok, 4 },
};
static const Method m_dev[] = {
    { "IDirect3DDevice7::QueryInterface", T_QueryInterface, 12 }, { "IDirect3DDevice7::AddRef", D_AddRef, 4 }, { "IDirect3DDevice7::Release", D_Release, 4 },
    { "IDirect3DDevice7::GetCaps", V_GetCaps, 8 }, { "IDirect3DDevice7::EnumTextureFormats", V_EnumTextureFormats, 12 },
    { "IDirect3DDevice7::BeginScene", S_ok, 4 }, { "IDirect3DDevice7::EndScene", S_ok, 4 }, { "IDirect3DDevice7::GetDirect3D", V_GetDirect3D, 8 },
    { "IDirect3DDevice7::SetRenderTarget", V_SetRenderTarget, 12 }, { "IDirect3DDevice7::GetRenderTarget", V_GetRenderTarget, 8 },
    { "IDirect3DDevice7::Clear", V_Clear, 28 }, { "IDirect3DDevice7::SetTransform", V_SetTransform, 12 },
    { "IDirect3DDevice7::GetTransform", V_GetTransform, 12 }, { "IDirect3DDevice7::SetViewport", V_SetViewport, 8 },
    { "IDirect3DDevice7::MultiplyTransform", V_MultiplyTransform, 12 }, { "IDirect3DDevice7::GetViewport", V_GetViewport, 8 },
    { "IDirect3DDevice7::SetMaterial", S_ok, 8 }, { "IDirect3DDevice7::GetMaterial", S_ok, 8 }, { "IDirect3DDevice7::SetLight", S_ok, 12 },
    { "IDirect3DDevice7::GetLight", S_ok, 12 }, { "IDirect3DDevice7::SetRenderState", V_SetRenderState, 12 },
    { "IDirect3DDevice7::GetRenderState", V_GetRenderState, 12 }, { "IDirect3DDevice7::BeginStateBlock", S_notimpl, 4 },
    { "IDirect3DDevice7::EndStateBlock", S_notimpl, 8 }, { "IDirect3DDevice7::PreLoad", S_ok, 8 },
    { "IDirect3DDevice7::DrawPrimitive", V_DrawPrimitive, 24 }, { "IDirect3DDevice7::DrawIndexedPrimitive", V_DrawIndexedPrimitive, 32 },
    { "IDirect3DDevice7::SetClipStatus", S_ok, 8 }, { "IDirect3DDevice7::GetClipStatus", S_notimpl, 8 },
    { "IDirect3DDevice7::DrawPrimitiveStrided", S_notimpl, 24 }, { "IDirect3DDevice7::DrawIndexedPrimitiveStrided", S_notimpl, 32 },
    { "IDirect3DDevice7::DrawPrimitiveVB", V_DrawPrimitiveVB, 24 }, { "IDirect3DDevice7::DrawIndexedPrimitiveVB", V_DrawIndexedPrimitiveVB, 32 },
    { "IDirect3DDevice7::ComputeSphereVisibility", S_notimpl, 24 }, { "IDirect3DDevice7::GetTexture", V_GetTexture, 12 },
    { "IDirect3DDevice7::SetTexture", V_SetTexture, 12 }, { "IDirect3DDevice7::GetTextureStageState", V_GetTextureStageState, 16 },
    { "IDirect3DDevice7::SetTextureStageState", V_SetTextureStageState, 16 }, { "IDirect3DDevice7::ValidateDevice", V_ValidateDevice, 8 },
    { "IDirect3DDevice7::ApplyStateBlock", S_notimpl, 8 }, { "IDirect3DDevice7::CaptureStateBlock", S_notimpl, 8 },
    { "IDirect3DDevice7::DeleteStateBlock", S_notimpl, 8 }, { "IDirect3DDevice7::CreateStateBlock", S_notimpl, 12 },
    { "IDirect3DDevice7::Load", V_Load, 24 }, { "IDirect3DDevice7::LightEnable", S_ok, 12 },
    { "IDirect3DDevice7::GetLightEnable", V_GetLightEnable, 12 }, { "IDirect3DDevice7::SetClipPlane", S_ok, 12 },
    { "IDirect3DDevice7::GetClipPlane", S_ok, 12 }, { "IDirect3DDevice7::GetInfo", V_GetInfo, 16 },
};
static const Method m_vb[] = {
    { "IDirect3DVertexBuffer7::QueryInterface", T_QueryInterface, 12 }, { "IDirect3DVertexBuffer7::AddRef", X_AddRef, 4 },
    { "IDirect3DVertexBuffer7::Release", B_Release, 4 }, { "IDirect3DVertexBuffer7::Lock", B_Lock, 16 },
    { "IDirect3DVertexBuffer7::Unlock", S_ok, 4 }, { "IDirect3DVertexBuffer7::ProcessVertices", S_notimpl, 32 },
    { "IDirect3DVertexBuffer7::GetVertexBufferDesc", B_GetDesc, 8 }, { "IDirect3DVertexBuffer7::Optimize", S_ok, 12 },
    { "IDirect3DVertexBuffer7::ProcessVerticesStrided", S_notimpl, 32 },
};
static const Method m_clip[] = {
    { "IDirectDrawClipper::QueryInterface", T_QueryInterface, 12 }, { "IDirectDrawClipper::AddRef", X_AddRef, 4 },
    { "IDirectDrawClipper::Release", X_Release, 4 }, { "IDirectDrawClipper::GetClipList", S_notimpl, 16 },
    { "IDirectDrawClipper::GetHWnd", C_GetHWnd, 8 }, { "IDirectDrawClipper::Initialize", S_ok, 12 },
    { "IDirectDrawClipper::IsClipListChanged", S_GetZero, 8 }, { "IDirectDrawClipper::SetClipList", S_ok, 12 },
    { "IDirectDrawClipper::SetHWnd", S_ok, 12 },
};
static const Method m_gamma[] = {
    { "IDirectDrawGammaControl::QueryInterface", T_QueryInterface, 12 }, { "IDirectDrawGammaControl::AddRef", X_AddRef, 4 },
    { "IDirectDrawGammaControl::Release", X_Release, 4 }, { "IDirectDrawGammaControl::GetGammaRamp", G_GetGammaRamp, 12 },
    { "IDirectDrawGammaControl::SetGammaRamp", G_SetGammaRamp, 12 },
};
static uint32_t build_vtable(const Method* m, uint32_t n)
{
    uint32_t vt = rt_malloc(4u * n);
    for (uint32_t i = 0; i < n; ++i) { uint32_t a = rt_register_hostfn(m[i].name, m[i].fn, m[i].pop); if (!a) return 0; ST32(vt + 4u * i, a); }
    return vt;
}
#define VT(m) build_vtable(m, sizeof m / sizeof m[0])
static int dd_init(void)
{
    if (g_dd) return 1;
    g_log = getenv("AVP2_DDRAW_LOG") != NULL;
    g_vt_dd = VT(m_dd); g_vt_surf = VT(m_surf); g_vt_d3d = VT(m_d3d); g_vt_dev = VT(m_dev);
    g_vt_vb = VT(m_vb); g_vt_clip = VT(m_clip); g_vt_gamma = VT(m_gamma);
    if (!g_vt_dd || !g_vt_surf || !g_vt_d3d || !g_vt_dev || !g_vt_vb || !g_vt_clip || !g_vt_gamma) return 0;
    g_scratch = rt_malloc(1024); g_strs = rt_malloc(256); memset(g_mem + g_strs, 0, 256);
    strcpy((char*)g_mem + g_strs, "Primary Display Driver"); strcpy((char*)g_mem + g_strs + 32, "display");
    strcpy((char*)g_mem + g_strs + 64, "Direct3D HAL"); strcpy((char*)g_mem + g_strs + 128, "Direct3D HAL");
    g_dd = new_obj(g_vt_dd, K_DD, 0); g_d3d_obj = new_obj(g_vt_d3d, K_D3D, 0); g_dev = new_obj(g_vt_dev, K_DEV, 0);
    dev_defaults(-1);
    return 1;
}

/* ======================= DDRAW.dll exports ======================= */
static uint32_t imp_DirectDrawCreate(CPU* c)
{
    uint32_t pp = A(1); if (!pp) return DDERR_INVALIDPARAMS;
    if (!dd_init()) return DDERR_OUTOFMEMORY;
    ST32(pp, g_dd); return DD_OK;
}
static uint32_t imp_DirectDrawCreateEx(CPU* c)
{
    if (!g_solid_fn && !getenv("AVP2_NOOVERLAY") && (g_solid_fn = rt_lifted_fn(GA_SOLID)) != NULL) rt_register_host(GA_SOLID, solid_hook);
    if (!g_fill_fn && !getenv("AVP2_NOOVERLAY") && (g_fill_fn = rt_lifted_fn(GA_FILL)) != NULL) rt_register_host(GA_FILL, fill_hook);
    uint32_t pp = A(1); if (!pp) return DDERR_INVALIDPARAMS;
    if (!dd_init()) return DDERR_OUTOFMEMORY;
    fprintf(stderr, "[ddraw] DirectDrawCreateEx: software DirectDraw 7 / Direct3D 7 (rt_ddraw.c + rt_raster.c)\n");
    ST32(pp, g_dd); return DD_OK;
}
static uint32_t imp_DirectDrawEnumerateA(CPU* c)
{
    if (!dd_init()) return DDERR_OUTOFMEMORY;
    uint32_t args[4] = { 0, g_strs, g_strs + 32, A(1) };
    rt_guest_call(c, A(0), args, 4);
    return DD_OK;
}
static uint32_t imp_DirectDrawEnumerateExA(CPU* c)
{
    if (!dd_init()) return DDERR_OUTOFMEMORY;
    uint32_t args[5] = { 0, g_strs, g_strs + 32, A(1), 0 };
    rt_guest_call(c, A(0), args, 5);
    return DD_OK;
}
const RtImpImpl rt_impls_ddraw[] = {
    { "DDRAW.dll", "DirectDrawCreate", imp_DirectDrawCreate, 12 },
    { "DDRAW.dll", "DirectDrawCreateEx", imp_DirectDrawCreateEx, 16 },
    { "DDRAW.dll", "DirectDrawEnumerateA", imp_DirectDrawEnumerateA, 8 },
    { "DDRAW.dll", "DirectDrawEnumerateExA", imp_DirectDrawEnumerateExA, 12 },
};
const uint32_t rt_nimpls_ddraw = sizeof rt_impls_ddraw / sizeof rt_impls_ddraw[0];
