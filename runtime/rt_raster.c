// Direct3D 7 drawing front end behind the fake device (rt_ddraw.c): records draws as backend-neutral frames (rt_gpu.h)
// and hands them to a drawing backend (rt_swr.c software, switch/rt_deko3d.c deko3d). Built with -O2 even in -O0 builds.
// This file: pixel formats, DXT decoding, texture decode cache, state capture, vertex fetch / transform / near clip /
// projection, the recording queue and flushing. What follows describes what the backends implement:
// Implements what d3d.ren draws with: transformed (XYZRHW) and untransformed (XYZ + world/view/projection,
// near-plane clipping) vertices; point/line/triangle lists, strips and fans, indexed or not; culling; z buffer
// (ZENABLE, ZWRITEENABLE, ZFUNC, ZBIAS); up to 8 texture stages with the D3DTOP combiner, mipmaps (per-pixel LOD),
// point or bilinear filtering, wrap/mirror/clamp addressing; specular add; vertex and table fog (w based);
// color key; alpha test; alpha blending with every D3DBLEND factor.
// Pixel centres are at integer coordinates (Direct3D 7 convention); the top-left fill rule decides shared edges.
#include "rt_game.h"
#include "rt_ddraw.h"
#include "rt_gpu.h"
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

uint32_t rr_stat_tris, rr_stat_pixels;
uint32_t rr_stat_tested, rr_frame;
double rr_dec_time, rr_dec_px; uint32_t rr_dec_n;

/* ---------------- pixel formats ---------------- */
uint32_t rr_load_pixel(const Surf* s, uint32_t x, uint32_t y)
{
    const uint8_t* p = g_mem + s->mem + y * s->pitch + x * s->bpp;
    switch (s->bpp) {
    case 1: return p[0];
    case 2: return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
    case 3: return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    default: { uint32_t v; memcpy(&v, p, 4); return v; }
    }
}
void rr_store_pixel(const Surf* s, uint32_t x, uint32_t y, uint32_t v)
{
    uint8_t* p = g_mem + s->mem + y * s->pitch + x * s->bpp;
    switch (s->bpp) {
    case 1: p[0] = (uint8_t)v; break;
    case 2: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); break;
    case 3: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break;
    default: memcpy(p, &v, 4); break;
    }
}
static inline uint32_t expand(uint32_t v, uint32_t nb) { return nb >= 8 ? v >> (nb - 8) : nb ? v * 255u / ((1u << nb) - 1u) : 0; }
uint32_t rr_unpack(const PixFmt* pf, uint32_t p)
{
    static const int dst[4] = { 16, 8, 0, 24 };
    uint32_t o = 0;
    for (int c = 0; c < 4; ++c) {
        uint32_t v = pf->nb[c] ? expand((p & pf->m[c]) >> pf->sh[c], pf->nb[c]) : (c == 3 ? 255u : 0u);
        o |= v << dst[c];
    }
    return o;
}
uint32_t rr_pack(const PixFmt* pf, uint32_t argb)
{
    static const int src[4] = { 16, 8, 0, 24 };
    uint32_t o = 0;
    for (int c = 0; c < 4; ++c) {
        uint32_t nb = pf->nb[c]; if (!nb) continue;
        uint32_t v = (argb >> src[c]) & 255u;
        v = nb >= 8 ? v << (nb - 8) : (v * ((1u << nb) - 1u) + 127u) / 255u;
        o |= (v << pf->sh[c]) & pf->m[c];
    }
    return o;
}
/* ---------------- DXT (S3TC) ---------------- */
uint32_t rr_dxt_size(uint32_t fourcc, uint32_t w, uint32_t h)
{
    uint32_t bs;
    switch (fourcc) {
    case 0x31545844u: bs = 8; break;                                       /* DXT1 */
    case 0x32545844u: case 0x33545844u: case 0x34545844u: case 0x35545844u: bs = 16; break;   /* DXT2..5 */
    default: return 0;
    }
    return ((w + 3u) / 4u) * ((h + 3u) / 4u) * bs;
}
static inline uint32_t c565(uint32_t c) { uint32_t r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u; return ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2); }
static inline uint32_t mix(uint32_t a, uint32_t b, uint32_t wa, uint32_t wb, uint32_t d)
{
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) o |= ((((a >> s) & 255u) * wa + ((b >> s) & 255u) * wb) / d) << s;
    return o;
}
static void dxt_decode(Surf* s)
{
    uint32_t fc = s->pf.fourcc, bw = (s->w + 3u) / 4u, bh = (s->h + 3u) / 4u, bs = fc == 0x31545844u ? 8u : 16u;
    const uint8_t* src = g_mem + s->mem;
    for (uint32_t by = 0; by < bh; ++by) for (uint32_t bx = 0; bx < bw; ++bx) {
        const uint8_t* b = src + (by * bw + bx) * bs;
        uint8_t alpha[16];
        const uint8_t* cb = b;
        if (bs == 16) {
            cb = b + 8;
            if (fc == 0x32545844u || fc == 0x33545844u) {                       /* explicit 4-bit alpha */
                for (int k = 0; k < 16; ++k) { uint32_t v = (b[k >> 1] >> ((k & 1) * 4)) & 15u; alpha[k] = (uint8_t)(v * 17u); }
            } else {                                                            /* interpolated alpha */
                uint32_t a0 = b[0], a1 = b[1], pal[8]; pal[0] = a0; pal[1] = a1;
                if (a0 > a1) for (int k = 1; k < 7; ++k) pal[k + 1] = ((7u - (uint32_t)k) * a0 + (uint32_t)k * a1) / 7u;
                else { for (int k = 1; k < 5; ++k) pal[k + 1] = ((5u - (uint32_t)k) * a0 + (uint32_t)k * a1) / 5u; pal[6] = 0; pal[7] = 255; }
                uint64_t bits = 0; for (int k = 0; k < 6; ++k) bits |= (uint64_t)b[2 + k] << (8 * k);
                for (int k = 0; k < 16; ++k) alpha[k] = (uint8_t)pal[(bits >> (3 * k)) & 7u];
            }
        } else memset(alpha, 255, 16);
        uint32_t c0 = (uint32_t)cb[0] | (uint32_t)cb[1] << 8, c1 = (uint32_t)cb[2] | (uint32_t)cb[3] << 8, col[4];
        col[0] = c565(c0); col[1] = c565(c1);
        int punch = bs == 8 && c0 <= c1;
        if (!punch) { col[2] = mix(col[0], col[1], 2, 1, 3); col[3] = mix(col[0], col[1], 1, 2, 3); }
        else { col[2] = mix(col[0], col[1], 1, 1, 2); col[3] = 0; }
        uint32_t idx = (uint32_t)cb[4] | (uint32_t)cb[5] << 8 | (uint32_t)cb[6] << 16 | (uint32_t)cb[7] << 24;
        for (int k = 0; k < 16; ++k) {
            uint32_t x = bx * 4u + (uint32_t)(k & 3), y = by * 4u + (uint32_t)(k >> 2);
            if (x >= s->w || y >= s->h) continue;
            uint32_t ci = (idx >> (2 * k)) & 3u, a = alpha[k];
            if (punch && ci == 3) a = 0;
            s->argb[y * s->w + x] = (a << 24) | col[ci];
        }
    }
}
/* ---------------- vertices ---------------- */
uint32_t rr_fvf_stride(uint32_t fvf)
{
    static const uint32_t pos[8] = { 0, 12, 16, 16, 20, 24, 28, 32 };
    uint32_t n = pos[(fvf >> 1) & 7u];
    if (fvf & 0x10u) n += 12;
    if (fvf & 0x20u) n += 4;
    if (fvf & 0x40u) n += 4;
    if (fvf & 0x80u) n += 4;
    uint32_t nt = (fvf >> 8) & 0xFu;
    for (uint32_t i = 0; i < nt; ++i) { static const uint32_t sz[4] = { 8, 12, 16, 4 }; n += sz[(fvf >> (16 + 2 * i)) & 3u]; }
    return n;
}
/* ---------------- recording (see rt_gpu.h) ----------------
   Draws are recorded as a backend-neutral frame: per draw a snapshot of the Direct3D state (RrState), its screen-space
   triangles and lines, and clears; textures are decoded when a draw is recorded (later changes to a texture do not
   affect earlier draws: a re-decode while draws are pending keeps the old copy until the flush). rr_flush hands the
   frame to rr_backend. It runs before a frame is presented, when a surface a pending draw writes is about to be read or
   written by the CPU (rr_flush_surf), and before a surface is destroyed. AVP2_RTHREADS=0: flush after every draw. */
static RrItem* g_items; static uint32_t g_nitems, g_capitems;
static RrState* g_states; static uint32_t g_nstates, g_capstates;
static RrTarget g_tgb[2][64], *g_tg = g_tgb[0]; static uint32_t g_ntg;
static RrTex* g_tex; static uint32_t g_ntex, g_captex;
static int g_cur_state = -1;
static uint32_t g_serial = 1;                    /* flush serial: the per-surface indices below are valid when it matches */
static uint32_t g_tg_ser[MAX_SURF], g_tex_ser[MAX_SURF], g_tex_ver[MAX_SURF];
static int16_t g_tg_idx[MAX_SURF]; static int32_t g_tex_idx[MAX_SURF];
static uint32_t** g_retired; static uint32_t g_nretired, g_capretired;
const RrBackend* rr_backend = &rr_swr;
static uint8_t g_cpu_has[MAX_SURF];                   /* this target was copied back since the last flush that drew into it */
/* the other set of recording buffers: a backend with finish() may still be drawing the previous frame from it. The retired texels
   it holds were replaced while that frame was recorded or drawn, so they go once it is done */
static struct { RrItem* items; RrState* states; RrTex* tex; uint32_t capitems, capstates, captex; uint32_t** retired; uint32_t nretired, capretired; } g_prev;
static void swap_buffers(void)                   /* after run(): it has waited for the frame in g_prev */
{
    for (uint32_t k = 0; k < g_prev.nretired; ++k) free(g_prev.retired[k]);
    g_prev.nretired = 0;
#define SW(T, a, b) do { T t_ = a; a = b; b = t_; } while (0)
    SW(RrItem*, g_items, g_prev.items); SW(uint32_t, g_capitems, g_prev.capitems);
    SW(RrState*, g_states, g_prev.states); SW(uint32_t, g_capstates, g_prev.capstates);
    SW(RrTex*, g_tex, g_prev.tex); SW(uint32_t, g_captex, g_prev.captex);
    SW(uint32_t**, g_retired, g_prev.retired); SW(uint32_t, g_nretired, g_prev.nretired); SW(uint32_t, g_capretired, g_prev.capretired);
#undef SW
    g_tg = g_tg == g_tgb[0] ? g_tgb[1] : g_tgb[0];
}
void rr_finish(void) { if (rr_backend->finish) rr_backend->finish(); }   /* nothing recorded earlier is being drawn any more */
static void retire(uint32_t* p)
{
    if (g_nretired == g_capretired) { g_capretired = g_capretired ? 2 * g_capretired : 64; g_retired = (uint32_t**)realloc(g_retired, sizeof(uint32_t*) * g_capretired); }
    g_retired[g_nretired++] = p;
}

static uint32_t ver_seq;                         /* texture versions, see rr_texture */
const uint32_t* rr_texture(int i)
{
    Surf* s = &g_surf[i];
    if (s->argb_valid) return s->argb;
    double t_dec = rr_now(); rr_dec_n++; rr_dec_px += (double)s->w * s->h;
    rr_flush_surf(i);                            /* a render target used as a texture: its pending draws first */
    if (s->argb && (g_nitems || rr_backend->finish)) { retire(s->argb); s->argb = NULL; }   /* recorded draws still read the old texels: keep them until rr_flush */
    if (!s->argb) s->argb = (uint32_t*)malloc(4u * s->w * s->h);
    /* ver_seq: unique across surfaces: a GPU backend caches textures by (surface index,
                                                    version), and a freed surface index is reused by a new texture */
    s->argb_ver = ++ver_seq;
    if (s->pf.fourcc) { dxt_decode(s); s->argb_valid = 1; rr_dec_time += rr_now() - t_dec; return s->argb; }
    uint32_t km = rr_key_mask(s), key = s->ck & km;
    int fast = s->pf.bits == 32 && s->pf.m[0] == 0xFF0000u && s->pf.m[1] == 0xFF00u && s->pf.m[2] == 0xFFu;
    for (uint32_t y = 0; y < s->h; ++y) {
        uint32_t* o = s->argb + y * s->w;
        if (fast && s->bpp == 4) {                 /* the common case (light maps): whole rows */
            const uint32_t* q = (const uint32_t*)(g_mem + s->mem + y * s->pitch); const uint32_t a = s->pf.m[3] ? 0 : 0xFF000000u, w = s->w;
            if (!s->has_ck) for (uint32_t x = 0; x < w; ++x) o[x] = q[x] | a;
            else for (uint32_t x = 0; x < w; ++x) o[x] = (q[x] & km) == key ? 0 : q[x] | a;
            continue;
        }
        for (uint32_t x = 0; x < s->w; ++x) {
            uint32_t p = rr_load_pixel(s, x, y);
            if (s->has_ck && (p & km) == key) { o[x] = 0; continue; }
            o[x] = fast ? (s->pf.m[3] ? p : p | 0xFF000000u) : rr_unpack(&s->pf, p);
        }
    }
    s->argb_valid = 1;
    rr_dec_time += rr_now() - t_dec;
    return s->argb;
}

void rr_flush(void);
static int tg_ref(int i)                         /* RrFrame.tg index of surface i (added on first use in this flush) */
{
    if (g_tg_ser[i] == g_serial) return g_tg_idx[i];
    if (g_ntg == 64) { rr_flush(); }             /* table full: start a new batch */
    const Surf* s = &g_surf[i]; RrTarget* t = &g_tg[g_ntg];
    t->surf = i; t->w = s->w; t->h = s->h; t->pitch = s->pitch; t->bpp = s->bpp;
    for (int c = 0; c < 4; ++c) t->mask[c] = s->depth ? 0 : s->pf.m[c];
    t->px = s->depth ? NULL : g_mem + s->mem; t->depth = s->depth;
    g_cpu_has[i] = 0; g_tg_ser[i] = g_serial; g_tg_idx[i] = (int16_t)g_ntg;
    return (int)g_ntg++;
}
static int tex_ref(int i)                        /* RrFrame.tex index of surface i's current decoded contents */
{
    const uint32_t* p = rr_texture(i);
    const Surf* s = &g_surf[i];
    if (g_tex_ser[i] == g_serial && g_tex_ver[i] == s->argb_ver) return g_tex_idx[i];
    if (g_ntex == g_captex) { g_captex = g_captex ? 2 * g_captex : 1024; g_tex = (RrTex*)realloc(g_tex, sizeof(RrTex) * g_captex); }
    RrTex* t = &g_tex[g_ntex]; t->surf = i; t->ver = s->argb_ver; t->w = s->w; t->h = s->h; t->argb = p;
    g_tex_ser[i] = g_serial; g_tex_ver[i] = s->argb_ver; g_tex_idx[i] = (int32_t)g_ntex;
    return (int)g_ntex++;
}
/* the current Direct3D state as an RrState; returns 0 when there is nothing to draw into */
static int capture(RrState* S)
{
    D3DState* g = &g_d3d; uint32_t* r = g->rs;
    if (!(g->target > 0 && g_surf[g->target].used)) return 0;
    const Surf* t = &g_surf[g->target];
    memset(S, 0, sizeof *S);
    S->target = (int16_t)tg_ref(g->target);
    int z = t->zbuf;
    S->zbuf = (r[7] && z > 0 && g_surf[z].used && g_surf[z].depth && g_surf[z].w >= t->w && g_surf[z].h >= t->h) ? (int16_t)tg_ref(z) : -1;
    S->zfunc = (uint8_t)r[23]; S->zwrite = r[14] != 0; S->zbias = (float)r[47] * 0.00002f;
    S->cx0 = g->vp_x > 0 ? g->vp_x : 0; S->cy0 = g->vp_y > 0 ? g->vp_y : 0;
    S->cx1 = g->vp_x + g->vp_w; S->cy1 = g->vp_y + g->vp_h;
    if (S->cx1 > (int)t->w || S->cx1 <= S->cx0) S->cx1 = (int)t->w;
    if (S->cy1 > (int)t->h || S->cy1 <= S->cy0) S->cy1 = (int)t->h;
    static int point = -1; if (point < 0) point = getenv("AVP2_POINT") != NULL;
    for (int s = 0; s < 8; ++s) {
        const uint32_t* ts = g->tss[s];
        if (ts[1] == 1) break;                                   /* D3DTOP_DISABLE ends the cascade */
        RrStage* st = &S->st[s];
        st->colorop = (uint8_t)ts[1]; st->ca1 = (uint8_t)ts[2]; st->ca2 = (uint8_t)ts[3]; st->alphaop = (uint8_t)ts[4]; st->aa1 = (uint8_t)ts[5]; st->aa2 = (uint8_t)ts[6];
        /* stages 0 and 1 read the coordinates fetch() put in a[8..9] / a[10..11]; others the set they name (0 or 1) */
        st->tci = s < 2 ? (uint8_t)s : ((ts[11] & 0xFFFFu) > 1 ? 1 : (uint8_t)(ts[11] & 0xFFFFu));
        st->addru = (uint8_t)ts[13]; st->addrv = (uint8_t)ts[14]; st->magf = (uint8_t)ts[16]; st->minf = (uint8_t)ts[17]; st->mipf = (uint8_t)ts[18];
        memcpy(&st->lodbias, &ts[19], 4);
        if (point) st->magf = st->minf = 1;
        int ti = g->tex[s];
        if (ti > 0 && g_surf[ti].used) {
            st->has_ck = (uint8_t)(g_surf[ti].has_ck != 0);
            for (int k = ti; k > 0 && st->nlv < 16 && g_surf[k].used; k = g_surf[k].next) {
                st->lv[st->nlv++] = tex_ref(k);
                if (!(g_surf[k].caps & 0x400000u)) break;          /* only mipmap chains have levels */
            }
        }
        S->nst = (uint8_t)(s + 1);
    }
    S->blend = r[27] != 0; S->sb = (uint8_t)r[19]; S->db = (uint8_t)r[20];
    S->atest = r[15] != 0; S->aref = (uint8_t)(r[24] & 255u); S->afunc = (uint8_t)r[25];
    S->ckey = r[41] != 0; S->spec = r[29] != 0;
    S->fog = r[28] != 0; S->fogtable = (uint8_t)r[35]; S->fogcolor = r[34];
    memcpy(&S->fstart, &r[36], 4); memcpy(&S->fend, &r[37], 4); memcpy(&S->fdens, &r[38], 4);
    S->tfactor = r[60];
    S->cull = (uint8_t)r[22];
    return 1;
}
static RrItem* new_item(int kind)
{
    if (g_nitems == g_capitems) { g_capitems = g_capitems ? 2 * g_capitems : 4096; g_items = (RrItem*)realloc(g_items, sizeof(RrItem) * g_capitems); }
    RrItem* it = &g_items[g_nitems++]; it->kind = kind; it->state = g_cur_state; return it;
}
static int record_state(void)                    /* the state of the draw being recorded; 0: no render target */
{
    if (g_nstates == g_capstates) { g_capstates = g_capstates ? 2 * g_capstates : 256; g_states = (RrState*)realloc(g_states, sizeof(RrState) * g_capstates); }
    uint32_t ser = g_serial;
    RrState tmp;
    if (!capture(&tmp)) return 0;
    if (ser != g_serial) { if (!capture(&tmp)) return 0; }   /* a table filled up and flushed mid-capture: indices are from the new batch */
    g_states[g_nstates] = tmp; g_cur_state = (int)g_nstates++;
    return 1;
}

#define NA RR_NA
typedef RrVtx Vtx;                               /* clip space (untransformed) or screen x y z + rhw */
static inline void unp(uint32_t p, float* o) { o[0] = (float)((p >> 16) & 255u) * (1.f / 255.f); o[1] = (float)((p >> 8) & 255u) * (1.f / 255.f); o[2] = (float)(p & 255u) * (1.f / 255.f); o[3] = (float)(p >> 24) * (1.f / 255.f); }
static void put_tri(const Vtx* a, const Vtx* b, const Vtx* c) { RrItem* it = new_item(RR_TRI); it->v[0] = *a; it->v[1] = *b; it->v[2] = *c; }
static void put_line(const Vtx* a, const Vtx* b) { RrItem* it = new_item(RR_LINE); it->v[0] = *a; it->v[1] = *b; }
/* ---------------- vertex processing ---------------- */
static Vtx* g_v; static uint32_t g_vcap;
static int g_untransformed;
static float g_mvp[16];
static void fetch(uint32_t fvf, uint32_t base, uint32_t n)
{
    if (g_vcap < n) { free(g_v); g_vcap = n + 256; g_v = (Vtx*)malloc(sizeof(Vtx) * g_vcap); }
    uint32_t stride = rr_fvf_stride(fvf), pk = (fvf >> 1) & 7u;
    static const uint32_t possz[8] = { 0, 12, 16, 16, 20, 24, 28, 32 };
    uint32_t off_n = possz[pk], off = off_n + ((fvf & 0x10u) ? 12u : 0u) + ((fvf & 0x20u) ? 4u : 0u);
    uint32_t off_d = off; if (fvf & 0x40u) off += 4;
    uint32_t off_s = off; if (fvf & 0x80u) off += 4;
    uint32_t nt = (fvf >> 8) & 0xFu, off_t[8];
    for (uint32_t i = 0; i < nt && i < 8; ++i) { static const uint32_t sz[4] = { 8, 12, 16, 4 }; off_t[i] = off; off += sz[(fvf >> (16 + 2 * i)) & 3u]; }
    int tci0 = (int)(g_d3d.tss[0][11] & 0xFFFFu), tci1 = (int)(g_d3d.tss[1][11] & 0xFFFFu);
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t* p = g_mem + base + i * stride;
        Vtx* o = &g_v[i]; float f[4] = { 0, 0, 0, 1 };
        memcpy(f, p, pk == 2 ? 16 : 12);
        if (pk != 2) f[3] = 1.f;
        if (g_untransformed) {
            const float* m = g_mvp;
            o->x = f[0] * m[0] + f[1] * m[4] + f[2] * m[8] + m[12];
            o->y = f[0] * m[1] + f[1] * m[5] + f[2] * m[9] + m[13];
            o->z = f[0] * m[2] + f[1] * m[6] + f[2] * m[10] + m[14];
            o->w = f[0] * m[3] + f[1] * m[7] + f[2] * m[11] + m[15];
        } else {
            if (!(f[3] > 0.f)) f[3] = 1.f;                        /* the full-screen flash layer has rhw 0: a flat layer, not one infinitely far away */
            o->x = f[0]; o->y = f[1]; o->z = f[2]; o->w = f[3];
        }
        uint32_t d = 0xFFFFFFFFu, s = 0xFF000000u;
        if (fvf & 0x40u) memcpy(&d, p + off_d, 4);
        if (fvf & 0x80u) memcpy(&s, p + off_s, 4);
        unp(d, o->a); unp(s, o->a + 4);
        o->a[8] = o->a[9] = o->a[10] = o->a[11] = 0.f;
        if (nt) {
            uint32_t s0 = (uint32_t)tci0 < nt ? (uint32_t)tci0 : 0u, s1 = (uint32_t)tci1 < nt ? (uint32_t)tci1 : 0u;
            memcpy(o->a + 8, p + off_t[s0], 8); memcpy(o->a + 10, p + off_t[s1], 8);
        }
    }
}
static void project(Vtx* v)
{
    float rhw = 1.f / v->w;
    v->x = (float)g_d3d.vp_x + (1.f + v->x * rhw) * (float)g_d3d.vp_w * 0.5f;
    v->y = (float)g_d3d.vp_y + (1.f - v->y * rhw) * (float)g_d3d.vp_h * 0.5f;
    v->z = g_d3d.vp_minz + v->z * rhw * (g_d3d.vp_maxz - g_d3d.vp_minz);
    v->w = rhw;
}
static void lerpv(const Vtx* a, const Vtx* b, float t, Vtx* o)
{
    o->x = a->x + (b->x - a->x) * t; o->y = a->y + (b->y - a->y) * t; o->z = a->z + (b->z - a->z) * t; o->w = a->w + (b->w - a->w) * t;
    for (int k = 0; k < NA; ++k) o->a[k] = a->a[k] + (b->a[k] - a->a[k]) * t;
}
static void emit_tri(const Vtx* a, const Vtx* b, const Vtx* c)
{
    if (!g_untransformed) { put_tri(a, b, c); return; }
    /* clip against the near plane z >= 0 (and w > 0) in clip space, then project */
    Vtx in[3] = { *a, *b, *c }, out[5]; int n = 0;
    for (int i = 0; i < 3; ++i) {
        const Vtx* p = &in[i]; const Vtx* q = &in[(i + 1) % 3];
        float dp = p->z, dq = q->z;
        if (p->w < 1e-6f) dp = fminf(dp, p->w - 1e-6f);
        if (q->w < 1e-6f) dq = fminf(dq, q->w - 1e-6f);
        if (dp >= 0) out[n++] = *p;
        if ((dp >= 0) != (dq >= 0)) { float t = dp / (dp - dq); lerpv(p, q, t, &out[n++]); }
    }
    if (n < 3) return;
    for (int i = 0; i < n; ++i) { if (out[i].w < 1e-6f) out[i].w = 1e-6f; project(&out[i]); }
    for (int i = 1; i + 1 < n; ++i) put_tri(&out[0], &out[i], &out[i + 1]);
}
static void emit_line(const Vtx* a, const Vtx* b)
{
    if (!g_untransformed) { put_line(a, b); return; }
    if (a->z < 0 || b->z < 0 || a->w <= 0 || b->w <= 0) return;
    Vtx p = *a, q = *b; project(&p); project(&q); put_line(&p, &q);
}

static void draw_impl(uint32_t prim, uint32_t fvf, uint32_t verts, uint32_t nv, uint32_t idx, uint32_t ni)
{
    if (!nv || nv > 1000000u) return;
    if (!record_state()) return;
    g_untransformed = ((fvf >> 1) & 7u) != 2u;
    if (g_untransformed) {                                        /* world * view * projection (row vectors) */
        float t[16];
        const float* w = g_d3d.m[1]; const float* v = g_d3d.m[2]; const float* p = g_d3d.m[3];
        for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) { float s = 0; for (int k = 0; k < 4; ++k) s += w[i * 4 + k] * v[k * 4 + j]; t[i * 4 + j] = s; }
        for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) { float s = 0; for (int k = 0; k < 4; ++k) s += t[i * 4 + k] * p[k * 4 + j]; g_mvp[i * 4 + j] = s; }
    }
    fetch(fvf, verts, nv);
    uint32_t n = idx ? ni : nv;
#define V(k) (&g_v[idx ? (LD16(idx + 2u * (k)) < nv ? LD16(idx + 2u * (k)) : 0u) : (k)])
    switch (prim) {
    case 1: for (uint32_t k = 0; k < n; ++k) emit_line(V(k), V(k)); break;
    case 2: for (uint32_t k = 0; k + 1 < n; k += 2) emit_line(V(k), V(k + 1)); break;
    case 3: for (uint32_t k = 0; k + 1 < n; ++k) emit_line(V(k), V(k + 1)); break;
    case 4: for (uint32_t k = 0; k + 2 < n; k += 3) emit_tri(V(k), V(k + 1), V(k + 2)); break;
    case 5: for (uint32_t k = 0; k + 2 < n; ++k) { if (k & 1) emit_tri(V(k + 1), V(k), V(k + 2)); else emit_tri(V(k), V(k + 1), V(k + 2)); } break;
    case 6: for (uint32_t k = 1; k + 1 < n; ++k) emit_tri(V(0), V(k), V(k + 1)); break;
    default: break;
    }
#undef V
}

static void clear_impl(uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, float z)
{
    int ti = g_d3d.target;
    if (!(ti > 0 && g_surf[ti].used)) return;
    const Surf* t = &g_surf[ti];
    int zi = t->zbuf, hasz = zi > 0 && g_surf[zi].used && g_surf[zi].depth;
    uint32_t raw = rr_pack(&t->pf, color);
    for (uint32_t r = 0; r < (count ? count : 1u); ++r) {
        int x0 = g_d3d.vp_x, y0 = g_d3d.vp_y, x1 = g_d3d.vp_x + g_d3d.vp_w, y1 = g_d3d.vp_y + g_d3d.vp_h;
        if (count && rects) { x0 = (int)LD32(rects + 16 * r); y0 = (int)LD32(rects + 16 * r + 4); x1 = (int)LD32(rects + 16 * r + 8); y1 = (int)LD32(rects + 16 * r + 12); }
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int)t->w) x1 = (int)t->w;
        if (y1 > (int)t->h) y1 = (int)t->h;
        if (x0 >= x1 || y0 >= y1) continue;
        uint32_t ser = g_serial;
        int a = tg_ref(ti), b = hasz ? tg_ref(zi) : -1;
        if (ser != g_serial) { a = tg_ref(ti); b = hasz ? tg_ref(zi) : -1; }   /* the table filled up and was flushed */
        RrItem* it = new_item(RR_CLEAR); it->state = -1;
        RrClear* c = &it->cl;
        c->target = (int16_t)a; c->zbuf = (int16_t)b; c->x0 = x0; c->y0 = y0; c->x1 = x1; c->y1 = y1;
        c->flags = flags; c->raw = raw; c->argb = color; c->z = z;
    }
}

int rr_pending(int i) { return g_nitems && i > 0 && i < MAX_SURF && g_tg_ser[i] == g_serial; }
/* the newest picture is (or will be) on the GPU: reading it with the CPU would cost a wait and a copy of the whole surface */
int rr_on_gpu(int i) { return rr_pending(i) || (rr_backend->present && i > 0 && i < MAX_SURF && g_tg_ser[i] && !g_cpu_has[i]); }
void rr_overlay(int i, int x0, int y0, int w, int h, uint32_t* argb)
{
    uint32_t ser = g_serial; int t = tg_ref(i); if (ser != g_serial) t = tg_ref(i);
    if (g_ntex == g_captex) { g_captex = g_captex ? 2 * g_captex : 1024; g_tex = (RrTex*)realloc(g_tex, sizeof(RrTex) * g_captex); }
    RrTex* x = &g_tex[g_ntex]; x->surf = MAX_SURF - 1; x->ver = ++ver_seq; x->w = (uint32_t)w; x->h = (uint32_t)h; x->argb = argb;   /* the last index: never a real surface */
    retire(argb);                                /* freed after the flush */
    if (g_nstates == g_capstates) { g_capstates = g_capstates ? 2 * g_capstates : 256; g_states = (RrState*)realloc(g_states, sizeof(RrState) * g_capstates); }
    RrState* S = &g_states[g_nstates]; memset(S, 0, sizeof *S);
    S->target = (int16_t)t; S->zbuf = -1; S->zfunc = 8; S->cull = 1; S->sb = 2; S->db = 1;
    S->cx1 = (int)g_surf[i].w; S->cy1 = (int)g_surf[i].h;
    S->atest = 1; S->aref = 0; S->afunc = 5;     /* alpha > 0 */
    S->nst = 1; RrStage* st = &S->st[0];
    st->colorop = st->alphaop = 2; st->ca1 = st->aa1 = 2;                    /* SELECTARG1, the texture */
    st->addru = st->addrv = 3; st->magf = st->minf = st->mipf = 1;           /* clamp, point, no mips */
    st->nlv = 1; st->lv[0] = (int32_t)g_ntex++;
    g_cur_state = (int)g_nstates++;
    Vtx v[4];
    for (int k = 0; k < 4; ++k) {
        memset(&v[k], 0, sizeof v[k]);
        v[k].x = (float)(x0 + ((k & 1) ? w : 0)) - 0.5f; v[k].y = (float)(y0 + ((k & 2) ? h : 0)) - 0.5f; v[k].w = 1.f;
        for (int a = 0; a < 4; ++a) v[k].a[a] = 1.f;
        v[k].a[7] = 1.f; v[k].a[8] = (k & 1) ? 1.f : 0.f; v[k].a[9] = (k & 2) ? 1.f : 0.f;
    }
    put_tri(&v[0], &v[1], &v[2]); put_tri(&v[2], &v[1], &v[3]);
}

/* ---------------- flushing ---------------- */
uint32_t rr_nflush;
double rr_flush_time;
static uint32_t* tg_argb(const RrTarget* t)      /* frame dumps: a colour target's pixels as ARGB, a z buffer's floats */
{
    if (!t->px) { if (!t->depth) return NULL; uint32_t* o = (uint32_t*)malloc(4u * t->w * t->h); memcpy(o, t->depth, 4u * t->w * t->h); return o; }
    const Surf* s = &g_surf[t->surf];
    uint32_t* o = (uint32_t*)malloc(4u * t->w * t->h);
    for (uint32_t y = 0; y < t->h; ++y) for (uint32_t x = 0; x < t->w; ++x) o[y * t->w + x] = rr_unpack(&s->pf, rr_load_pixel(s, x, y));
    return o;
}
volatile int rr_dump_request;                    /* set by a platform layer (Switch: L3 + R3): dump every flush of this frame */
void rr_flush(void)
{
    if (g_nitems) {
        static int dumpf = -2; static uint32_t dumpk;
        if (dumpf == -2) { const char* e = getenv("AVP2_DUMPFRAME"); dumpf = e ? atoi(e) : -1; }
        {   /* AVP2_DUMPEVERY=N: also dump frame N, 2N, ... (at most 10 frames) */
            static int every = -2, ndone; static uint32_t lastf = ~0u;
            if (every == -2) { const char* e = getenv("AVP2_DUMPEVERY"); every = e ? atoi(e) : 0; }
            if (every > 0 && ndone < 10 && rr_frame != lastf && rr_frame % (uint32_t)every == 0) { lastf = rr_frame; ndone++; rr_dump_request = 1; }
        }
        if (rr_dump_request) { rr_dump_request = 0; dumpf = (int)rr_frame; dumpk = 0; }
        rr_nflush++;
        RrFrame f = { g_tg, g_ntg, g_tex, g_ntex, g_states, g_nstates, g_items, g_nitems };
        int dump = (int)rr_frame == dumpf;
        uint32_t* before[64] = { 0 }; uint32_t* after[64] = { 0 };
        /* a GPU backend holds the targets: read them back first, so "after" is the GPU's own result */
        if (dump) for (uint32_t k = 0; k < g_ntg; ++k) { if (rr_backend->sync_to_cpu) rr_backend->sync_to_cpu(g_tg[k].surf); before[k] = tg_argb(&g_tg[k]); }
        double t = rr_now();
        rr_backend->run(&f);
        double dt = rr_now() - t; rr_flush_time += dt; rr_time += dt;
        if (dump) {
            char path[96];
#ifdef __SWITCH__
            snprintf(path, sizeof path, GAME_DIR "/rrdump_%d_%u.rrd", dumpf, dumpk++);
#else
            snprintf(path, sizeof path, "rrdump_%d_%u.rrd", dumpf, dumpk++);
#endif
            for (uint32_t k = 0; k < g_ntg; ++k) { if (rr_backend->sync_to_cpu) rr_backend->sync_to_cpu(g_tg[k].surf); after[k] = tg_argb(&g_tg[k]); }
            rr_dump_write(path, &f, before, after);
            fprintf(stderr, "[raster] wrote %s (%u items, %u states, %u textures, %u targets)\n", path, g_nitems, g_nstates, g_ntex, g_ntg);
            for (uint32_t k = 0; k < g_ntg; ++k) { free(before[k]); free(after[k]); }
        }
        if (rr_backend->finish) swap_buffers();
    }
    g_nitems = g_nstates = g_ntg = g_ntex = 0; g_cur_state = -1; g_serial++;
    if (rr_backend->finish) return;              /* the frame being drawn may still read them: swap_buffers */
    for (uint32_t k = 0; k < g_nretired; ++k) free(g_retired[k]);
    g_nretired = 0;
}
void rr_flush_surf(int i)                        /* surface i is about to be read or written: finish the draws that write it */
{
    static int synclog = -1; if (synclog < 0) synclog = getenv("AVP2_SYNCLOG") != NULL;
    if (synclog && i > 0 && i < MAX_SURF && g_tg_ser[i]) { static unsigned n; if (n++ < 100000) fprintf(stderr, "[sync] surf %d (%ux%u) from %p\n", i, g_surf[i].w, g_surf[i].h, __builtin_return_address(0)); }
    if (g_nitems && (i <= 0 || i >= MAX_SURF || g_tg_ser[i] == g_serial)) rr_flush();
    if (i > 0 && i < MAX_SURF && g_tg_ser[i]) { rr_backend->sync_to_cpu(i); g_cpu_has[i] = 1; }   /* never drawn into: the CPU copy is the only one */
}
void rr_surf_written(int i) { if (i > 0 && i < MAX_SURF && g_tg_ser[i]) rr_backend->cpu_wrote(i); }
int rr_present(int i, int x0, int y0, int x1, int y1)
{
    rr_flush();
    extern int rt_render_shot_next(void);          /* a screenshot of this frame needs the pixels on the CPU */
    if (rr_backend->present && !rt_render_shot_next() && rr_backend->present(i, x0, y0, x1, y1)) return 1;
    rr_backend->sync_to_cpu(i);
    return 0;
}

/* timing: seconds spent in the rasterizer (draws + clears), read by rt_render_frame for the frame log */
double rr_time;
#ifdef _WIN32
double rr_now(void) { static double f; LARGE_INTEGER t; if (!f) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = (double)q.QuadPart; } QueryPerformanceCounter(&t); return (double)t.QuadPart / f; }
#else
#include <time.h>
double rr_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec; }
#endif
static int immediate(void) { static int v = -1; if (v < 0) { const char* e = getenv("AVP2_RTHREADS"); v = e && atoi(e) == 0; } return v; }
void rr_draw(uint32_t prim, uint32_t fvf, uint32_t verts, uint32_t nv, uint32_t idx, uint32_t ni)
{
    static int logf = -2; if (logf == -2) { const char* e = getenv("AVP2_DRAWLOG"); logf = e ? atoi(e) : -1; }
    uint32_t t0 = rr_stat_tris, w0 = rr_stat_pixels, s0 = rr_stat_tested;
    double t = rr_now();
    draw_impl(prim, fvf, verts, nv, idx, ni);
    RrState S; int have = g_cur_state >= 0; int tw = 0, th = 0;
    if (have) { S = g_states[g_cur_state]; if (S.nst && S.st[0].nlv) { tw = (int)g_tex[S.st[0].lv[0]].w; th = (int)g_tex[S.st[0].lv[0]].h; } }
    if (immediate()) rr_flush();                 /* AVP2_RTHREADS=0: draw now (per-draw times and pixel counts) */
    double dt = rr_now() - t; rr_time += dt;
    if ((int)rr_frame == logf && have) {         /* AVP2_DRAWLOG=frame: one line per draw of that frame (counts need AVP2_RTHREADS=0) */
        const RrStage* p = &S.st[0];
        fprintf(stderr, "[draw] us=%.0f prim=%u fvf=%x nv=%u ni=%u tris=%u tested=%u written=%u nst=%d tex0=%dx%d lv=%d f=%d/%d/%d op=%d,%d blend=%d %d/%d z=%d/%d at=%d fog=%d/%d spec=%d\n",
            dt * 1e6, prim, fvf, nv, ni, rr_stat_tris - t0, rr_stat_tested - s0, rr_stat_pixels - w0, S.nst, tw, th, S.nst ? p->nlv : 0,
            S.nst ? p->magf : 0, S.nst ? p->minf : 0, S.nst ? p->mipf : 0, S.nst ? p->colorop : 0, S.nst > 1 ? S.st[1].colorop : 0,
            S.blend, S.sb, S.db, S.zbuf >= 0, S.zwrite, S.atest, S.fog, S.fogtable, S.spec);
    }
}
void rr_clear(uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, float z)
{
    double t = rr_now(); clear_impl(count, rects, flags, color, z);
    if (immediate()) rr_flush();
    rr_time += rr_now() - t;
}
/* DirectDraw COLORFILL of a surface the 3D pipeline draws into: recorded as a clear (in order with the draws), so a GPU
   backend clears its image instead of reading the target back, filling it on the CPU and uploading it again.
   0 = not a 3D target yet: the caller fills on the CPU. */
int rr_colorfill(int i, int x0, int y0, int x1, int y1, uint32_t raw)
{
    if (i <= 0 || i >= MAX_SURF || !g_tg_ser[i] || g_surf[i].depth || !g_surf[i].used) return 0;
    Surf* s = &g_surf[i];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)s->w) x1 = (int)s->w;
    if (y1 > (int)s->h) y1 = (int)s->h;
    if (x0 >= x1 || y0 >= y1) return 1;
    double t = rr_now();
    int a = tg_ref(i);
    RrItem* it = new_item(RR_CLEAR); it->state = -1;
    RrClear* c = &it->cl;
    c->target = (int16_t)a; c->zbuf = -1; c->x0 = x0; c->y0 = y0; c->x1 = x1; c->y1 = y1;
    c->flags = 1; c->raw = raw; c->argb = rr_unpack(&s->pf, raw); c->z = 0.f;
    s->argb_valid = 0;
    if (immediate()) rr_flush();
    rr_time += rr_now() - t;
    return 1;
}
