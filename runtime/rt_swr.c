// Software rasterizer: the PC drawing backend for the recorded frames of rt_raster.c (see rt_gpu.h).
// Draws transformed screen-space triangles, lines and clears into RrTarget.px / RrTarget.depth with the Direct3D 7
// rules: z buffer (ZFUNC, ZWRITEENABLE, ZBIAS); up to 8 texture stages with the D3DTOP combiner, mipmaps (per-pixel LOD),
// point or bilinear filtering, wrap/mirror/clamp addressing; specular add; vertex and table fog (w based); color key;
// alpha test; alpha blending with every D3DBLEND factor. Pixel centres are at integer coordinates; the top-left fill rule
// decides shared edges. Runs on AVP2_RTHREADS worker threads (default: logical CPUs), each over the whole frame in order
// on its own 2-row stripes: the same pixels as one thread. Built -O2 even in -O0 builds.
#include "rt_ddraw.h"
#include "rt_gpu.h"
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#define NA RR_NA
typedef RrVtx Vtx;
static uint32_t tg_load(const RrTarget* t, int x, int y)
{
    const uint8_t* p = t->px + (uint32_t)y * t->pitch + (uint32_t)x * t->bpp;
    switch (t->bpp) { case 1: return p[0]; case 2: return (uint32_t)p[0] | ((uint32_t)p[1] << 8); case 3: return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16); default: { uint32_t v; memcpy(&v, p, 4); return v; } }
}
static void tg_store(const RrTarget* t, int x, int y, uint32_t v)
{
    uint8_t* p = t->px + (uint32_t)y * t->pitch + (uint32_t)x * t->bpp;
    switch (t->bpp) { case 1: p[0] = (uint8_t)v; break; case 2: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); break; case 3: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break; default: memcpy(p, &v, 4); break; }
}
static void pf_from_masks(PixFmt* pf, const RrTarget* t)
{
    memset(pf, 0, sizeof *pf); pf->bits = t->bpp * 8;
    for (int c = 0; c < 4; ++c) {
        uint32_t m = t->mask[c]; pf->m[c] = m;
        if (m) { pf->sh[c] = (uint8_t)__builtin_ctz(m); pf->nb[c] = (uint8_t)__builtin_popcount(m); }
    }
}
typedef struct { const uint32_t* p; int w, h; } Level;
typedef struct {
    int colorop, ca1, ca2, alphaop, aa1, aa2;
    int has_tex, has_ck, nlv, tci;
    int addru, addrv, magf, minf, mipf;
    float lodbias, lodk;                                        /* lodk: per-triangle log2 term of the mipmap level */
    Level lv[16];
} Stage;
typedef struct {
    const RrTarget* t; uint8_t* tbase; int fast32; PixFmt pf;
    float* depth; int zw, zfunc, zwrite; float zbias;
    int cx0, cy0, cx1, cy1;
    int nst; Stage st[8];
    int blend, sb, db, atest, aref, afunc, ckey, spec;
    int fog, fogtable; float fogc[3], fstart, fend, fdens;
    float tf[4];
    int cull;
    int na, ai[NA], dolod;            /* attributes the current state reads (indices into Vtx.a) */
} Ctx;
/* X is the context being drawn with: the recording one (X0) on the engine's thread, a snapshot on a worker */
static Ctx X0;
static __thread Ctx* XP = &X0;
#define X (*XP)
static __thread int TID, NT = 1;                 /* this worker's index and the worker count: rows are owned in stripes */
static __thread uint32_t t_tris, t_tested, t_pixels;
#define RR_MAXT 64                                  /* most worker threads */
#define RR_STRIPE 1                                 /* rows are owned in stripes of 1 << RR_STRIPE rows */
#define OWNS_ROW(y) (NT == 1 || (((y) >> RR_STRIPE) % NT) == TID)

static inline float clamp01(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }
static inline void unp(uint32_t p, float* o) { o[0] = (float)((p >> 16) & 255u) * (1.f / 255.f); o[1] = (float)((p >> 8) & 255u) * (1.f / 255.f); o[2] = (float)(p & 255u) * (1.f / 255.f); o[3] = (float)(p >> 24) * (1.f / 255.f); }
static inline float ffloor(float v) { int i = (int)v; return (float)(i - (v < (float)i)); }   /* floorf for |v| < 2^31 */
static inline float fast_log2(float v) { union { float f; uint32_t i; } u = { v }; return (float)(int32_t)u.i * (1.f / 8388608.f) - 127.f; }

/* ---------------- texture sampling ---------------- */
static inline int wrapi(int i, int n, int mode)
{
    switch (mode) {
    case 2: { int p = 2 * n; i %= p; if (i < 0) i += p; return i < n ? i : p - 1 - i; }   /* mirror */
    case 3: case 4: return i < 0 ? 0 : i >= n ? n - 1 : i;                                 /* clamp, border */
    default: if (!(n & (n - 1))) return i & (n - 1); i %= n; return i < 0 ? i + n : i;   /* wrap (power of two: mask) */
    }
}
static inline void sample(const Stage* st, float u, float v, float lod, float* o, int* keyed)
{
    int L = 0;
    if (st->nlv > 1 && st->mipf != 1) { int l = (int)(lod + 0.5f); L = l < 0 ? 0 : l >= st->nlv ? st->nlv - 1 : l; }
    const Level* lv = &st->lv[L];
    int filt = lod <= 0.f ? st->magf : st->minf;
    float fu = u * (float)lv->w, fv = v * (float)lv->h;
    if (!(fu > -1e6f && fu < 1e6f)) fu = 0.f;
    if (!(fv > -1e6f && fv < 1e6f)) fv = 0.f;
    if (filt >= 2) {
        fu -= 0.5f; fv -= 0.5f;
        float x0 = ffloor(fu), y0 = ffloor(fv), ax = fu - x0, ay = fv - y0;
        int ix = (int)x0, iy = (int)y0;
        int xa = wrapi(ix, lv->w, st->addru), xb = wrapi(ix + 1, lv->w, st->addru), ya = wrapi(iy, lv->h, st->addrv), yb = wrapi(iy + 1, lv->h, st->addrv);
        uint32_t p00 = lv->p[ya * lv->w + xa], p10 = lv->p[ya * lv->w + xb], p01 = lv->p[yb * lv->w + xa], p11 = lv->p[yb * lv->w + xb];
        if (st->has_ck) {                                         /* the nearest texel decides a color-keyed hole */
            uint32_t n = ax < 0.5f ? (ay < 0.5f ? p00 : p01) : (ay < 0.5f ? p10 : p11);
            if (!n) { *keyed = 1; }
        }
        /* 8-bit fixed-point weights on packed pixels, two channels per 32-bit lane pair (like 8-bit hardware filtering) */
        uint32_t wx = (uint32_t)(ax * 256.f), wy = (uint32_t)(ay * 256.f);
        if (wx > 256u) wx = 256u;
        if (wy > 256u) wy = 256u;
#define LERP2(a, b, w) ((((a) & 0xFF00FFu) * (256u - (w)) + ((b) & 0xFF00FFu) * (w)) >> 8 & 0xFF00FFu)
        uint32_t rb0 = LERP2(p00, p10, wx), ag0 = LERP2(p00 >> 8, p10 >> 8, wx);
        uint32_t rb1 = LERP2(p01, p11, wx), ag1 = LERP2(p01 >> 8, p11 >> 8, wx);
        uint32_t p = LERP2(rb0, rb1, wy) | LERP2(ag0, ag1, wy) << 8;
#undef LERP2
        unp(p, o);
        return;
    }
    int ix = wrapi((int)ffloor(fu), lv->w, st->addru), iy = wrapi((int)ffloor(fv), lv->h, st->addrv);
    uint32_t p = lv->p[iy * lv->w + ix];
    if (st->has_ck && !p) *keyed = 1;
    unp(p, o);
}

/* ---------------- texture stage combiner ---------------- */
static inline void getarg(const Ctx* C, int sel, const float* dif, const float* cur, const float* tex, const float* spc, float* o)
{
    const float* s;
    switch (sel & 0xF) { case 0: s = dif; break; case 2: s = tex; break; case 3: s = C->tf; break; case 4: s = spc; break; default: s = cur; break; }
    o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = s[3];
    if (sel & 0x10) { o[0] = 1 - o[0]; o[1] = 1 - o[1]; o[2] = 1 - o[2]; o[3] = 1 - o[3]; }
    if (sel & 0x20) o[0] = o[1] = o[2] = o[3];
}
static inline float op1(const Ctx* C, int op, float a, float b, float aa, float ba, const float* dif, const float* cur, const float* tex)
{
    switch (op) {
    case 2: return a;
    case 3: return b;
    case 4: return a * b;
    case 5: return clamp01(2 * a * b);
    case 6: return clamp01(4 * a * b);
    case 7: return clamp01(a + b);
    case 8: return clamp01(a + b - 0.5f);
    case 9: return clamp01(2 * (a + b - 0.5f));
    case 10: return clamp01(a - b);
    case 11: return clamp01(a + b - a * b);
    case 12: return a * dif[3] + b * (1 - dif[3]);
    case 13: return a * tex[3] + b * (1 - tex[3]);
    case 14: return a * C->tf[3] + b * (1 - C->tf[3]);
    case 15: return clamp01(a + b * (1 - tex[3]));
    case 16: return a * cur[3] + b * (1 - cur[3]);
    case 18: return clamp01(a + aa * b);
    case 19: return clamp01(a * b + aa);
    case 20: return clamp01(a + (1 - aa) * b);
    case 21: return clamp01((1 - a) * b + aa);
    default: (void)ba; return a * b;
    }
}

/* ---------------- one pixel ---------------- */
static inline float blendf(int f, int alpha, const float* s, const float* d, int c)
{
    switch (f) {
    case 1: return 0.f;
    case 2: return 1.f;
    case 3: return s[c];
    case 4: return 1 - s[c];
    case 5: return s[3];
    case 6: return 1 - s[3];
    case 7: return d[3];
    case 8: return 1 - d[3];
    case 9: return d[c];
    case 10: return 1 - d[c];
    case 11: return alpha ? 1.f : (s[3] < 1 - d[3] ? s[3] : 1 - d[3]);
    case 12: return s[3];
    case 13: return 1 - s[3];
    default: return 1.f;
    }
}
static inline int cmpf(int f, float a, float b)
{
    switch (f) { case 1: return 0; case 2: return a < b; case 3: return a == b; case 4: return a <= b; case 5: return a > b; case 6: return a != b; case 7: return a >= b; default: return 1; }
}
static inline void shade(const Ctx* restrict C, uint32_t* restrict cnt, int x, int y, float z, float q, const float* a, const float* lod)
{
    cnt[0]++;
    float* dp = NULL;
    if (C->depth) { dp = &C->depth[y * C->zw + x]; if (!cmpf(C->zfunc, z, *dp)) return; }
    const float* dif = a; const float* spc = a + 4;
    float cur[4] = { dif[0], dif[1], dif[2], dif[3] }, tex[4], a1[4], a2[4];
    int keyed = 0;
    for (int s = 0; s < C->nst; ++s) {
        const Stage* st = &C->st[s];
        if (st->has_tex) sample(st, a[8 + 2 * st->tci], a[9 + 2 * st->tci], lod[s], tex, &keyed);
        else tex[0] = tex[1] = tex[2] = tex[3] = 1.f;
        getarg(C, st->ca1, dif, cur, tex, spc, a1); getarg(C, st->ca2, dif, cur, tex, spc, a2);
        float r[4];
        for (int c = 0; c < 3; ++c) r[c] = op1(C, st->colorop, a1[c], a2[c], a1[3], a2[3], dif, cur, tex);
        if (st->alphaop != 1) {
            getarg(C, st->aa1, dif, cur, tex, spc, a1); getarg(C, st->aa2, dif, cur, tex, spc, a2);
            r[3] = op1(C, st->alphaop, a1[3], a2[3], a1[3], a2[3], dif, cur, tex);
        } else r[3] = cur[3];
        cur[0] = r[0]; cur[1] = r[1]; cur[2] = r[2]; cur[3] = r[3];
    }
    if (keyed && C->ckey) return;
    if (C->spec) { cur[0] = clamp01(cur[0] + spc[0]); cur[1] = clamp01(cur[1] + spc[1]); cur[2] = clamp01(cur[2] + spc[2]); }
    if (C->fog) {
        float f;
        if (C->fogtable) {
            float w = q > 1e-20f ? 1.f / q : 1e20f;
            if (C->fogtable == 3) f = C->fend > C->fstart ? (C->fend - w) / (C->fend - C->fstart) : 1.f;
            else if (C->fogtable == 1) f = expf(-C->fdens * w);
            else { float t = C->fdens * w; f = expf(-t * t); }
        } else f = spc[3];
        f = clamp01(f);
        for (int c = 0; c < 3; ++c) cur[c] = f * cur[c] + (1 - f) * C->fogc[c];
    }
    if (C->atest && !cmpf(C->afunc, (float)(int)(cur[3] * 255.f + 0.5f), (float)C->aref)) return;
    uint8_t* pp = C->fast32 ? C->tbase + (uint32_t)y * C->t->pitch + 4u * (uint32_t)x : NULL;
    if (C->blend) {
        float d[4];
        uint32_t dpix = pp ? (pp[0] | ((uint32_t)pp[1] << 8) | ((uint32_t)pp[2] << 16) | 0xFF000000u) : rr_unpack(&C->pf, tg_load(C->t, x, y));
        unp(dpix, d);
        float sbf[4], dbf[4];
        int sb = C->sb, db = C->db;
        if (sb == 12) { sb = 5; db = 6; } else if (sb == 13) { sb = 6; db = 5; }
        for (int c = 0; c < 4; ++c) { sbf[c] = blendf(sb, c == 3, cur, d, c); dbf[c] = blendf(db, c == 3, cur, d, c); }
        for (int c = 0; c < 4; ++c) cur[c] = clamp01(cur[c] * sbf[c] + d[c] * dbf[c]);
    }
    uint32_t out = ((uint32_t)(cur[3] * 255.f + 0.5f) << 24) | ((uint32_t)(cur[0] * 255.f + 0.5f) << 16) | ((uint32_t)(cur[1] * 255.f + 0.5f) << 8) | (uint32_t)(cur[2] * 255.f + 0.5f);
    if (pp) { pp[0] = (uint8_t)out; pp[1] = (uint8_t)(out >> 8); pp[2] = (uint8_t)(out >> 16); pp[3] = 0xFF; }
    else tg_store(C->t, x, y, rr_pack(&C->pf, out));
    if (dp && C->zwrite) *dp = z;
    cnt[1]++;
}

/* ---------------- triangles ---------------- */
typedef struct { float dx, dy, c; } Plane;
static inline Plane plane(float f0, float f1, float f2, const Vtx* a, const Vtx* b, const Vtx* c, float inv)
{
    Plane p;
    p.dx = ((f1 - f0) * (c->y - a->y) - (f2 - f0) * (b->y - a->y)) * inv;
    p.dy = ((f2 - f0) * (b->x - a->x) - (f1 - f0) * (c->x - a->x)) * inv;
    p.c = f0 - p.dx * a->x - p.dy * a->y;
    return p;
}
static void tri(const Vtx* a, const Vtx* b, const Vtx* c)
{
    const Ctx* C = XP; const int tid = TID, nt = NT; uint32_t cnt[2] = { 0, 0 };
#define OWNS(y) (nt == 1 || (((y) >> RR_STRIPE) % nt) == tid)
    float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
    if (!(area > 1e-12f || area < -1e-12f)) return;
    if ((C->cull == 2 && area > 0) || (C->cull == 3 && area < 0)) return;
    float minx = fminf(a->x, fminf(b->x, c->x)), maxx = fmaxf(a->x, fmaxf(b->x, c->x));
    float miny = fminf(a->y, fminf(b->y, c->y)), maxy = fmaxf(a->y, fmaxf(b->y, c->y));
    if (!(minx > -1e7f && maxx < 1e7f && miny > -1e7f && maxy < 1e7f)) return;
    int x0 = (int)ceilf(minx), x1 = (int)floorf(maxx), y0 = (int)ceilf(miny), y1 = (int)floorf(maxy);
    if (x0 < C->cx0) x0 = C->cx0;
    if (y0 < C->cy0) y0 = C->cy0;
    if (x1 >= C->cx1) x1 = C->cx1 - 1;
    if (y1 >= C->cy1) y1 = C->cy1 - 1;
    if (x0 > x1 || y0 > y1) return;
    if (tid == 0) t_tris++;
    if (nt > 1) {                                  /* none of this worker's rows: skip the setup */
        int mine = 0;
        for (int sy = y0 >> RR_STRIPE; sy <= (y1 >> RR_STRIPE) && sy - (y0 >> RR_STRIPE) < nt && !mine; ++sy) if (sy % nt == tid) mine = 1;
        if (!mine) return;
    }
    /* edges, oriented so the inside is >= 0; top-left edges include their boundary */
    const Vtx* v[3] = { a, b, c };
    float sgn = area > 0 ? 1.f : -1.f;
    float eA[3], eB[3], eC[3]; int tl[3];
    for (int i = 0; i < 3; ++i) {
        const Vtx* p = v[i]; const Vtx* q = v[(i + 1) % 3];
        float dx = q->x - p->x, dy = q->y - p->y;
        eA[i] = -dy * sgn; eB[i] = dx * sgn; eC[i] = (dy * p->x - dx * p->y) * sgn;
        tl[i] = area > 0 ? (dy < 0 || (dy == 0 && dx > 0)) : (dy > 0 || (dy == 0 && dx < 0));
    }
    float inv = 1.f / area;
    Plane pz = plane(a->z, b->z, c->z, a, b, c, inv), pq = plane(a->w, b->w, c->w, a, b, c, inv);
    Plane pa[NA];
    for (int k = 0; k < NA; ++k) pa[k] = plane(a->a[k] * a->w, b->a[k] * b->w, c->a[k] * c->w, a, b, c, inv);
    float lod[8] = { 0 }; int dolod[8] = { 0 };
    float lodk[8] = { 0 };
    for (int s = 0; s < C->nst; ++s) {                                 /* texel area per pixel = |det M| / q^3 */
        const Stage* st = &C->st[s];
        if (!st->has_tex) continue;
        const Plane* U = &pa[8 + 2 * st->tci]; const Plane* V = &pa[9 + 2 * st->tci];
        double det = (double)U->dx * ((double)V->dy * pq.c - (double)V->c * pq.dy) - (double)U->dy * ((double)V->dx * pq.c - (double)V->c * pq.dx) + (double)U->c * ((double)V->dx * pq.dy - (double)V->dy * pq.dx);
        double t = fabs(det) * st->lv[0].w * st->lv[0].h;
        lodk[s] = t > 0 ? (float)log2(t) : -100.f;
        dolod[s] = 1;
    }
    float zb = C->zbias;
    int na = C->na; const int* ai = C->ai;
    float at[NA] = { 0 }, num[NA], step[NA];
    for (int j = 0; j < na; ++j) step[j] = pa[ai[j]].dx;
    for (int y = y0; y <= y1; ++y) {
        if (!OWNS(y)) continue;
        float fy = (float)y;
        /* the span of this row: the inside of a triangle row is contiguous, so start from a superset found from the edge
           equations and walk inwards with the exact per-pixel test (same pixels as testing every pixel of the box) */
        float K[3]; int xs = x0, xe = x1, empty = 0;
        for (int i = 0; i < 3; ++i) {
            K[i] = eB[i] * fy + eC[i];
            if (eA[i] > 0) { float t = -K[i] / eA[i]; if (t > (float)xs) { int v = (int)floorf(t) - 1; if (v > xs) xs = v; } }
            else if (eA[i] < 0) { float t = -K[i] / eA[i]; if (t < (float)xe) { int v = (int)ceilf(t) + 1; if (v < xe) xe = v; } }
            else if (K[i] < 0 || (K[i] == 0 && !tl[i])) empty = 1;
        }
        if (empty) continue;
#define INSIDE(xx) ({ float _f = (float)(xx); int _in = 1; for (int _i = 0; _i < 3; ++_i) { float _e = eA[_i] * _f + K[_i]; if (_e < 0 || (_e == 0 && !tl[_i])) { _in = 0; break; } } _in; })
        while (xs <= xe && !INSIDE(xs)) ++xs;
        while (xe >= xs && !INSIDE(xe)) --xe;
#undef INSIDE
        if (xs > xe) continue;
        float fx = (float)xs;
        float q = pq.dx * fx + pq.dy * fy + pq.c, z = pz.dx * fx + pz.dy * fy + pz.c - zb;
        for (int j = 0; j < na; ++j) num[j] = pa[ai[j]].dx * fx + pa[ai[j]].dy * fy + pa[ai[j]].c;
        const float* zrow = C->depth ? C->depth + y * C->zw : NULL;
        for (int x = xs; x <= xe; ++x) {
            if (zrow && !cmpf(C->zfunc, z, zrow[x])) cnt[0]++;      /* fails the depth test: skip the divide and the attributes */
            else {
                float qq = q > 0 ? q : 1e-20f, rq = 1.f / qq;
                for (int j = 0; j < na; ++j) at[ai[j]] = num[j] * rq;
                if (C->dolod) { float lq = fast_log2(qq); for (int s = 0; s < C->nst; ++s) if (dolod[s]) lod[s] = 0.5f * lodk[s] - 1.5f * lq + C->st[s].lodbias; }
                shade(C, cnt, x, y, z, qq, at, lod);
            }
            q += pq.dx; z += pz.dx;
            for (int j = 0; j < na; ++j) num[j] += step[j];
        }
    }
    t_tested += cnt[0]; t_pixels += cnt[1];
#undef OWNS
}
static void line(const Vtx* a, const Vtx* b)
{
    const Ctx* C = XP; uint32_t cnt[2] = { 0, 0 };
    float dx = b->x - a->x, dy = b->y - a->y;
    int n = (int)fmaxf(fabsf(dx), fabsf(dy)); if (n > 8192) return;
    float lod[8] = { 0 };
    for (int i = 0; i <= n; ++i) {
        float t = n ? (float)i / (float)n : 0.f;
        int x = (int)floorf(a->x + dx * t + 0.5f), y = (int)floorf(a->y + dy * t + 0.5f);
        if (x < C->cx0 || x >= C->cx1 || y < C->cy0 || y >= C->cy1 || !OWNS_ROW(y)) continue;
        float at[NA]; for (int k = 0; k < NA; ++k) at[k] = a->a[k] + (b->a[k] - a->a[k]) * t;
        shade(C, cnt, x, y, a->z + (b->z - a->z) * t, a->w + (b->w - a->w) * t, at, lod);
    }
    t_tested += cnt[0]; t_pixels += cnt[1];
}

static int g_nthreads = -1;
static int swr_threads(void)
{
    if (g_nthreads < 0) {
        const char* e = getenv("AVP2_RTHREADS");
        int n;
        if (e) n = atoi(e);
        else {
#ifdef _WIN32
            SYSTEM_INFO si; GetSystemInfo(&si); n = (int)si.dwNumberOfProcessors;
#elif defined(__SWITCH__)
            n = 3;                    /* the cores an application may use */
#else
            n = (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
        }
        if (n > RR_MAXT) n = RR_MAXT;
        g_nthreads = n < 1 ? 1 : n;
        fprintf(stderr, "[raster] software backend, %d thread%s\n", g_nthreads, g_nthreads == 1 ? "" : "s");
    }
    return g_nthreads;
}
int g_nthreads_dbg(void) { return g_nthreads > 0 ? g_nthreads : 1; }
double rr_busy_sum, rr_busy_max;
static double g_busy[RR_MAXT];
static void fold_stats(void)
{
    __atomic_fetch_add(&rr_stat_tris, t_tris, __ATOMIC_RELAXED); __atomic_fetch_add(&rr_stat_tested, t_tested, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rr_stat_pixels, t_pixels, __ATOMIC_RELAXED); t_tris = t_tested = t_pixels = 0;
}

/* ---------------- recorded state -> Ctx ---------------- */
static void ctx_from_state(Ctx* c, const RrFrame* f, const RrState* S)
{
    c->t = &f->tg[S->target]; c->tbase = c->t->px; pf_from_masks(&c->pf, c->t);
    c->fast32 = c->t->bpp == 4 && c->t->mask[0] == 0xFF0000u && c->t->mask[1] == 0xFF00u && c->t->mask[2] == 0xFFu;
    if (S->zbuf >= 0) { c->depth = f->tg[S->zbuf].depth; c->zw = (int)f->tg[S->zbuf].w; } else { c->depth = NULL; c->zw = 0; }
    c->zfunc = S->zfunc; c->zwrite = S->zwrite; c->zbias = S->zbias;
    c->cx0 = S->cx0; c->cy0 = S->cy0; c->cx1 = S->cx1; c->cy1 = S->cy1;
    c->nst = S->nst;
    for (int s = 0; s < S->nst; ++s) {
        const RrStage* r = &S->st[s]; Stage* st = &c->st[s];
        st->colorop = r->colorop; st->ca1 = r->ca1; st->ca2 = r->ca2; st->alphaop = r->alphaop; st->aa1 = r->aa1; st->aa2 = r->aa2;
        st->tci = r->tci; st->addru = r->addru; st->addrv = r->addrv; st->magf = r->magf; st->minf = r->minf; st->mipf = r->mipf;
        st->lodbias = r->lodbias; st->has_tex = r->nlv > 0; st->has_ck = r->has_ck; st->nlv = r->nlv;
        for (int k = 0; k < r->nlv; ++k) { const RrTex* t = &f->tex[r->lv[k]]; st->lv[k].p = t->argb; st->lv[k].w = (int)t->w; st->lv[k].h = (int)t->h; }
    }
    c->blend = S->blend; c->sb = S->sb; c->db = S->db; c->atest = S->atest; c->aref = S->aref; c->afunc = S->afunc;
    c->ckey = S->ckey; c->spec = S->spec; c->fog = S->fog; c->fogtable = S->fogtable;
    c->fogc[0] = (float)((S->fogcolor >> 16) & 255u) / 255.f; c->fogc[1] = (float)((S->fogcolor >> 8) & 255u) / 255.f; c->fogc[2] = (float)(S->fogcolor & 255u) / 255.f;
    c->fstart = S->fstart; c->fend = S->fend; c->fdens = S->fdens;
    unp(S->tfactor, c->tf);
    c->cull = S->cull;
    {   int spc = c->spec || (c->fog && !c->fogtable), t0 = 0, t1 = 0;     /* the attributes this state reads */
        c->dolod = 0;
        for (int s = 0; s < c->nst; ++s) {
            const Stage* st = &c->st[s];
            int sel[4] = { st->ca1, st->ca2, st->aa1, st->aa2 };
            for (int k = 0; k < 4; ++k) if ((sel[k] & 0xF) == 4) spc = 1;
            if (st->has_tex) { if (st->tci) t1 = 1; else t0 = 1; c->dolod = 1; }
        }
        c->na = 0;
        for (int k = 0; k < 4; ++k) c->ai[c->na++] = k;
        if (spc) for (int k = 4; k < 8; ++k) c->ai[c->na++] = k;
        if (t0) { c->ai[c->na++] = 8; c->ai[c->na++] = 9; }
        if (t1) { c->ai[c->na++] = 10; c->ai[c->na++] = 11; }
    }
}

/* ---------------- running a frame ---------------- */
static const RrFrame* g_f;
static Ctx* g_ctxs; static uint32_t g_capctx;
static void do_clear(const RrClear* c)
{
    const RrTarget* t = c->target >= 0 ? &g_f->tg[c->target] : NULL;
    const RrTarget* z = c->zbuf >= 0 ? &g_f->tg[c->zbuf] : NULL;
    for (int y = c->y0; y < c->y1; ++y) {
        if (!OWNS_ROW(y)) continue;
        if ((c->flags & 1u) && t && t->px) {
            if (t->bpp == 4) { uint32_t* p = (uint32_t*)(t->px + (uint32_t)y * t->pitch); for (int x = c->x0; x < c->x1; ++x) p[x] = c->raw; }
            else for (int x = c->x0; x < c->x1; ++x) tg_store(t, x, y, c->raw);
        }
        if ((c->flags & 2u) && z && z->depth && (uint32_t)y < z->h) for (int x = c->x0; x < c->x1 && (uint32_t)x < z->w; ++x) z->depth[(uint32_t)y * z->w + (uint32_t)x] = c->z;
    }
}
static void run_items(int tid, int nt)
{
    double tb = rr_now();
    TID = tid; NT = nt;
    for (uint32_t i = 0; i < g_f->nit; ++i) {
        const RrItem* it = &g_f->it[i];
        if (it->kind == RR_CLEAR) { do_clear(&it->cl); continue; }
        XP = &g_ctxs[it->state];
        if (it->kind == RR_TRI) tri(&it->v[0], &it->v[1], &it->v[2]);
        else line(&it->v[0], &it->v[1]);
    }
    XP = &X0; TID = 0; NT = 1;
    fold_stats();
    g_busy[tid] = rr_now() - tb;
}
#ifdef _WIN32
static HANDLE g_go[RR_MAXT], g_done; static volatile LONG g_pending;
/* AVP2_RPROF=1: a sampling profiler for the workers. Every ~1 ms each busy worker is paused and its instruction pointer
   counted; rprof.txt (in the current folder) gets "count rva" lines, refreshed every 500 flushes. Map them to source
   lines with: addr2line -f -i -e avp2_host_O1.exe 0x<ImageBase + rva>. */
static HANDLE g_wth[RR_MAXT]; static volatile LONG g_wbusy[RR_MAXT];
#define RPROF_N 65536
static uint64_t g_pk[RPROF_N]; static uint32_t g_pc[RPROF_N]; static volatile LONG g_psamples;
static DWORD WINAPI prof_thread(LPVOID p)
{
    (void)p; timeBeginPeriod(1);
    for (;;) {
        Sleep(1);
        for (int k = 1; k < g_nthreads; ++k) {
            if (!g_wth[k] || !g_wbusy[k]) continue;
            if (SuspendThread(g_wth[k]) == (DWORD)-1) continue;
            CONTEXT cx; memset(&cx, 0, sizeof cx); cx.ContextFlags = CONTEXT_CONTROL;
            if (g_wbusy[k] && GetThreadContext(g_wth[k], &cx)) {
                uint64_t ip = cx.Rip; uint32_t h = (uint32_t)((ip * 0x9E3779B97F4A7C15ull) >> 48);
                for (uint32_t n = 0; n < RPROF_N; ++n, h = (h + 1) & (RPROF_N - 1)) {
                    if (g_pk[h] == ip) { g_pc[h]++; break; }
                    if (!g_pk[h]) { g_pk[h] = ip; g_pc[h] = 1; break; }
                }
                InterlockedIncrement(&g_psamples);
            }
            ResumeThread(g_wth[k]);
        }
    }
    return 0;
}
static void prof_dump(void)
{
    FILE* f = fopen("rprof.txt", "w"); if (!f) return;
    uint64_t base = (uint64_t)(uintptr_t)GetModuleHandleA(NULL);
    fprintf(f, "# %ld samples\n", (long)g_psamples);
    for (uint32_t i = 0; i < RPROF_N; ++i) if (g_pk[i]) fprintf(f, "%u %llx\n", g_pc[i], (unsigned long long)(g_pk[i] - base));
    fclose(f);
}
static DWORD WINAPI worker(LPVOID p)
{
    int k = (int)(intptr_t)p;
    for (;;) { WaitForSingleObject(g_go[k], INFINITE); g_wbusy[k] = 1; run_items(k, g_nthreads); g_wbusy[k] = 0; if (InterlockedDecrement(&g_pending) == 0) SetEvent(g_done); }
    return 0;
}
static void pool_run(void)
{
    static int started;
    int n = g_nthreads;
    if (!started) {
        g_done = CreateEventA(NULL, FALSE, FALSE, NULL);
        for (int k = 1; k < n; ++k) { g_go[k] = CreateEventA(NULL, FALSE, FALSE, NULL); g_wth[k] = CreateThread(NULL, 1u << 20, worker, (LPVOID)(intptr_t)k, 0, NULL); }
        if (getenv("AVP2_RPROF")) CloseHandle(CreateThread(NULL, 1u << 16, prof_thread, NULL, 0, NULL));
        started = 1;
    }
    g_pending = n - 1;
    for (int k = 1; k < n; ++k) SetEvent(g_go[k]);
    run_items(0, n);
    if (n > 1) WaitForSingleObject(g_done, INFINITE);
    { static uint32_t nf; if (g_psamples && ++nf % 500 == 0) prof_dump(); }
}
#else
#include <pthread.h>
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cv_go = PTHREAD_COND_INITIALIZER, g_cv_done = PTHREAD_COND_INITIALIZER;
static unsigned g_gen; static int g_pending;
static void* worker(void* p)
{
    int k = (int)(intptr_t)p; unsigned seen = 0;
    for (;;) {
        pthread_mutex_lock(&g_mx); while (g_gen == seen) pthread_cond_wait(&g_cv_go, &g_mx); seen = g_gen; pthread_mutex_unlock(&g_mx);
        run_items(k, g_nthreads);
        pthread_mutex_lock(&g_mx); if (--g_pending == 0) pthread_cond_signal(&g_cv_done); pthread_mutex_unlock(&g_mx);
    }
    return NULL;
}
static void pool_run(void)
{
    static int started;
    int n = g_nthreads;
    if (!started) { for (int k = 1; k < n; ++k) { pthread_t t; pthread_create(&t, NULL, worker, (void*)(intptr_t)k); pthread_detach(t); } started = 1; }
    pthread_mutex_lock(&g_mx); g_pending = n - 1; ++g_gen; pthread_cond_broadcast(&g_cv_go); pthread_mutex_unlock(&g_mx);
    run_items(0, n);
    pthread_mutex_lock(&g_mx); while (g_pending > 0) pthread_cond_wait(&g_cv_done, &g_mx); pthread_mutex_unlock(&g_mx);
}
#endif

static void swr_run(const RrFrame* f)
{
    int n = swr_threads();
    if (g_capctx < f->nst) { g_capctx = f->nst + 256; free(g_ctxs); g_ctxs = (Ctx*)malloc(sizeof(Ctx) * g_capctx); }
    for (uint32_t k = 0; k < f->nst; ++k) ctx_from_state(&g_ctxs[k], f, &f->st[k]);
    g_f = f;
    if (n == 1) run_items(0, 1);
    else pool_run();
    double m = 0; for (int k = 0; k < n; ++k) { rr_busy_sum += g_busy[k]; if (g_busy[k] > m) m = g_busy[k]; } rr_busy_max += m;
    g_f = NULL;
}
static void swr_nop(int surf) { (void)surf; }
const RrBackend rr_swr = { "software", swr_run, swr_nop, swr_nop, NULL };
