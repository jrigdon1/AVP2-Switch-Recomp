// Windows text output for the guest (the engine's text_mgr.cpp): fonts, memory DCs, DIB sections and TextOutA. It draws with a small
// TrueType rasterizer of its own, so PC and Switch share the code; the platform layer only hands over a font file (rt_host_font: Arial on
// PC, the console's shared font on Switch; AVP2_FONT=<file.ttf> overrides both). The engine only asks "is this pixel set", so glyphs are 1 bit.
#include "rt.h"
#include "rt_host.h"
#include "rt_font.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---------------- TrueType file ---------------- */
typedef struct {
    const uint8_t* d; size_t n; int ok, faces_bold;
    uint32_t glyf, glyf_n, loca, loca_n, hmtx, hmtx_n, cmap, cmap_n; int nglyph, nhm, locfmt, upem;
    float cap, xh, mean;                          /* heights of H and x, mean advance of A-Z a-z: all in em */
} Ttf;
static uint32_t U8(const Ttf* t, uint32_t o) { return o < t->n ? t->d[o] : 0u; }
static uint32_t U16(const Ttf* t, uint32_t o) { return U8(t, o) << 8 | U8(t, o + 1); }
static int S16(const Ttf* t, uint32_t o) { return (int16_t)U16(t, o); }
static uint32_t U32(const Ttf* t, uint32_t o) { return U16(t, o) << 16 | U16(t, o + 2); }

static int ttf_glyph(const Ttf* t, uint32_t ch)   /* cmap formats 4 and 12 */
{
    uint32_t c = t->cmap, n = U16(t, c + 2), best = 0; int bf = 0;
    for (uint32_t i = 0; i < n && i < 64; ++i) {
        uint32_t pl = U16(t, c + 4 + 8 * i), en = U16(t, c + 6 + 8 * i), s = c + U32(t, c + 8 + 8 * i); int f = (int)U16(t, s);
        if (!(pl == 0 || (pl == 3 && (en == 1 || en == 10)))) continue;
        if ((f == 4 || f == 12) && f > bf) { bf = f; best = s; }
    }
    if (bf == 12) {
        uint32_t g = U32(t, best + 12); if (g > 100000) g = 100000;
        for (uint32_t i = 0; i < g; ++i) { uint32_t p = best + 16 + 12 * i, a = U32(t, p), b = U32(t, p + 4); if (ch >= a && ch <= b) return (int)(U32(t, p + 8) + ch - a); }
    } else if (bf == 4) {
        uint32_t sx = U16(t, best + 6);
        for (uint32_t i = 0; i < sx; i += 2) {
            uint32_t end = U16(t, best + 14 + i), st = U16(t, best + 16 + sx + i);
            if (ch > end) continue;
            if (ch < st) return 0;
            uint32_t delta = U16(t, best + 16 + 2 * sx + i), rp = best + 16 + 3 * sx + i, ro = U16(t, rp);
            if (!ro) return (int)((ch + delta) & 0xFFFF);
            uint32_t g = U16(t, rp + ro + 2 * (ch - st)); return g ? (int)((g + delta) & 0xFFFF) : 0;
        }
    }
    return 0;
}
static int ttf_adv(const Ttf* t, int g) { if (t->nhm <= 0) return t->upem / 2; if (g >= t->nhm) g = t->nhm - 1; return (int)U16(t, t->hmtx + 4u * (uint32_t)g); }
static uint32_t ttf_data(const Ttf* t, int g)     /* 0 = no outline */
{
    if (g < 0 || g >= t->nglyph) return 0;
    uint32_t a = t->locfmt ? U32(t, t->loca + 4u * (uint32_t)g) : 2 * U16(t, t->loca + 2u * (uint32_t)g);
    uint32_t b = t->locfmt ? U32(t, t->loca + 4u * (uint32_t)g + 4) : 2 * U16(t, t->loca + 2u * (uint32_t)g + 2);
    return b > a && b <= t->glyf_n ? t->glyf + a : 0;
}
static int ttf_ymax(const Ttf* t, uint32_t ch) { uint32_t o = ttf_data(t, ttf_glyph(t, ch)); return o ? S16(t, o + 8) : 0; }
static int ttf_open(Ttf* t, const uint8_t* d, size_t n)
{
    memset(t, 0, sizeof *t); t->d = d; t->n = n;
    uint32_t o = 0; if (U32(t, 0) == 0x74746366u) o = U32(t, 12);      /* 'ttcf': first face */
    uint32_t v = U32(t, o), nt = U16(t, o + 4), head = 0, hhea = 0, maxp = 0;
    if (v != 0x00010000u && v != 0x74727565u) return 0;                 /* no CFF outlines */
    for (uint32_t i = 0; i < nt && i < 100; ++i) {
        uint32_t e = o + 12 + 16 * i, tag = U32(t, e), p = U32(t, e + 8), l = U32(t, e + 12);
        if (p >= n || l > n - p) continue;
        switch (tag) {
        case 0x68656164u: head = p; break; case 0x68686561u: hhea = p; break; case 0x6D617870u: maxp = p; break;
        case 0x676C7966u: t->glyf = p; t->glyf_n = l; break; case 0x6C6F6361u: t->loca = p; t->loca_n = l; break;
        case 0x686D7478u: t->hmtx = p; t->hmtx_n = l; break; case 0x636D6170u: t->cmap = p; t->cmap_n = l; break;
        }
    }
    if (!head || !hhea || !maxp || !t->glyf || !t->loca || !t->hmtx || !t->cmap) return 0;
    t->upem = (int)U16(t, head + 18); t->locfmt = S16(t, head + 50) != 0; t->nglyph = (int)U16(t, maxp + 4); t->nhm = (int)U16(t, hhea + 34);
    if (t->upem < 16) return 0;
    int sum = 0; for (int c = 0; c < 26; ++c) sum += ttf_adv(t, ttf_glyph(t, 'A' + (uint32_t)c)) + ttf_adv(t, ttf_glyph(t, 'a' + (uint32_t)c));
    t->mean = (float)sum / 52.f / (float)t->upem; t->cap = (float)ttf_ymax(t, 'H') / (float)t->upem; t->xh = (float)ttf_ymax(t, 'x') / (float)t->upem;
    return t->ok = t->mean > .05f && t->cap > .1f && t->xh > .05f;
}

/* ---------------- glyph outline -> pixels ---------------- */
typedef struct { float x0, y0, x1, y1; } Seg;
typedef struct { Seg s[4096]; int n; float sx, capy, xhy, cap, xh; } Out;   /* y: font units, the parts below x-height / between x-height and cap height scaled apart */
static float map_y(const Out* o, float y) { return y <= o->xh ? y * o->xhy / o->xh : y <= o->cap ? o->xhy + (y - o->xh) * (o->capy - o->xhy) / (o->cap - o->xh) : y * o->capy / o->cap; }
static void seg(Out* o, float x0, float y0, float x1, float y1)
{
    if (o->n >= 4096) return;
    Seg* s = &o->s[o->n]; s->x0 = x0 * o->sx; s->x1 = x1 * o->sx; s->y0 = map_y(o, y0); s->y1 = map_y(o, y1); if (s->y0 != s->y1) ++o->n;
}
static void quad(Out* o, float x0, float y0, float cx, float cy, float x1, float y1)
{
    float px = x0, py = y0;
    for (int i = 1; i <= 6; ++i) { float u = (float)i / 6.f, v = 1 - u, x = v * v * x0 + 2 * u * v * cx + u * u * x1, y = v * v * y0 + 2 * u * v * cy + u * u * y1; seg(o, px, py, x, y); px = x; py = y; }
}
static void outline(const Ttf* t, Out* o, int g, const float m[6], int depth)
{
    uint32_t p = ttf_data(t, g); if (!p || depth > 4) return;
    int nc = S16(t, p); p += 10;
    if (nc < 0) {                                  /* made of other glyphs */
        for (int k = 0; k < 16; ++k) {
            uint32_t fl = U16(t, p); int gi = (int)U16(t, p + 2); p += 4; float e, f, a = 1, b = 0, c = 0, d = 1;
            if (fl & 1) { e = (float)S16(t, p); f = (float)S16(t, p + 2); p += 4; } else { e = (float)(int8_t)U8(t, p); f = (float)(int8_t)U8(t, p + 1); p += 2; }
            if (!(fl & 2)) e = f = 0;
            if (fl & 8) { a = d = (float)S16(t, p) / 16384.f; p += 2; }
            else if (fl & 0x40) { a = (float)S16(t, p) / 16384.f; d = (float)S16(t, p + 2) / 16384.f; p += 4; }
            else if (fl & 0x80) { a = (float)S16(t, p) / 16384.f; b = (float)S16(t, p + 2) / 16384.f; c = (float)S16(t, p + 4) / 16384.f; d = (float)S16(t, p + 6) / 16384.f; p += 8; }
            float q[6] = { m[0] * a + m[2] * b, m[1] * a + m[3] * b, m[0] * c + m[2] * d, m[1] * c + m[3] * d, m[0] * e + m[2] * f + m[4], m[1] * e + m[3] * f + m[5] };
            outline(t, o, gi, q, depth + 1);
            if (!(fl & 0x20)) break;
        }
        return;
    }
    enum { MAXP = 2000 }; static uint8_t fl[MAXP]; static float X[MAXP], Y[MAXP];
    uint32_t ends = p; int np = nc ? (int)U16(t, p + 2u * (uint32_t)(nc - 1)) + 1 : 0; if (np <= 0 || np > MAXP) return;
    p += 2u * (uint32_t)nc; p += 2 + U16(t, p);
    for (int i = 0; i < np;) { uint32_t f = U8(t, p++); int r = f & 8 ? (int)U8(t, p++) + 1 : 1; while (r-- && i < np) fl[i++] = (uint8_t)f; }
    int v = 0; for (int i = 0; i < np; ++i) { if (fl[i] & 2) { int d = (int)U8(t, p++); v += fl[i] & 16 ? d : -d; } else if (!(fl[i] & 16)) { v += S16(t, p); p += 2; } X[i] = (float)v; }
    v = 0;     for (int i = 0; i < np; ++i) { if (fl[i] & 4) { int d = (int)U8(t, p++); v += fl[i] & 32 ? d : -d; } else if (!(fl[i] & 32)) { v += S16(t, p); p += 2; } Y[i] = (float)v; }
    for (int i = 0; i < np; ++i) { float x = X[i], y = Y[i]; X[i] = m[0] * x + m[2] * y + m[4]; Y[i] = m[1] * x + m[3] * y + m[5]; }
    for (int c = 0, a = 0; c < nc; ++c) {
        int b = (int)U16(t, ends + 2u * (uint32_t)c), n = b - a + 1; if (b >= np || n < 1) return;
        if (n >= 2) {
            int s0 = -1; for (int i = 0; i < n; ++i) if (fl[a + i] & 1) { s0 = i; break; }
            float sx, sy; int first = s0 < 0 ? 0 : s0 + 1, cnt = s0 < 0 ? n : n - 1;
            if (s0 < 0) { sx = (X[a] + X[b]) / 2; sy = (Y[a] + Y[b]) / 2; } else { sx = X[a + s0]; sy = Y[a + s0]; }
            float px = sx, py = sy, cx = 0, cy = 0; int hc = 0;
            for (int k = 0; k < cnt; ++k) {
                int i = a + (first + k) % n;
                if (fl[i] & 1) { if (hc) quad(o, px, py, cx, cy, X[i], Y[i]); else seg(o, px, py, X[i], Y[i]); px = X[i]; py = Y[i]; hc = 0; }
                else { if (hc) { float mx = (cx + X[i]) / 2, my = (cy + Y[i]) / 2; quad(o, px, py, cx, cy, mx, my); px = mx; py = my; } cx = X[i]; cy = Y[i]; hc = 1; }
            }
            if (hc) quad(o, px, py, cx, cy, sx, sy); else seg(o, px, py, sx, sy);
        }
        a = b + 1;
    }
}

struct RtFont { Ttf* t; int h, base, synth, it, ul; float sx, cap, xh; struct { int done, w, x0, bw; uint8_t* px; } g[256]; };
static Ttf g_face[2]; static int g_opened;
static void faces_open(void)
{
    if (g_opened) return;
    g_opened = 1;
    for (int b = 0; b < 2; ++b) {
        size_t n = 0; const uint8_t* d = NULL; int isb = 0; const char* e = getenv("AVP2_FONT");
        if (e && *e) { FILE* f = fopen(e, "rb"); if (f) { fseek(f, 0, SEEK_END); long l = ftell(f); rewind(f); uint8_t* m = l > 0 ? (uint8_t*)malloc((size_t)l) : NULL; if (m && fread(m, 1, (size_t)l, f) == (size_t)l) { d = m; n = (size_t)l; } fclose(f); } }
        if (!d) d = rt_host_font(b, &n, &isb);
        if (d && ttf_open(&g_face[b], d, n)) g_face[b].faces_bold = isb;
        else fprintf(stderr, "[font] no usable %s font file (%u bytes): some menu text will be missing\n", b ? "bold" : "normal", (unsigned)n);
    }
    if (g_face[0].ok) fprintf(stderr, "[font] text font: %d glyphs, cap height %.2f, x-height %.2f, mean width %.2f em\n", g_face[0].nglyph, g_face[0].cap, g_face[0].xh, g_face[0].mean);
}
RtFont* rt_font_new(int height, int width, int bold, int italic, int underline)
{
    faces_open();
    RtFont* f = (RtFont*)calloc(1, sizeof *f); if (!f) return NULL;
    int h = height < 0 ? (int)lroundf((float)-height * 1.117f) : height ? height : 16;   /* negative = em height; Arial's cell is 1.117 em */
    if (h < 4) h = 4;
    if (h > 200) h = 200;
    f->h = h; f->it = italic; f->ul = underline; f->t = &g_face[bold ? 1 : 0];
    if (!f->t->ok) f->t = &g_face[0];
    f->synth = bold && !f->t->faces_bold;
    /* whatever the font file is, it gets Arial's proportions: cap height 0.641, x-height 0.465, baseline at 0.81 of the cell; a width of w means
       letters as wide as GDI draws Arial with that width (measured with tests/imports/unit_font.c) */
    f->cap = (float)lroundf(.641f * (float)h); f->xh = (float)lroundf(.465f * (float)h); f->base = (int)lroundf(.81f * (float)h);
    if (f->xh < 1) f->xh = 1;
    if (f->cap <= f->xh) f->cap = f->xh + 1;
    if (f->t->ok) { float want = (width ? (float)abs(width) / (bold ? .479f : .441f) : (float)h / 1.117f) * (bold ? .565f : .515f); f->sx = want / (f->t->mean * (float)f->t->upem); }
    return f;
}
void rt_font_free(RtFont* f) { if (f) { for (int i = 0; i < 256; ++i) free(f->g[i].px); free(f); } }
static const uint16_t k_cp1252[32] = { 0x20AC, 0x2022, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x2022, 0x017D, 0x2022,
                                       0x2022, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x2022, 0x017E, 0x0178 };
static void glyph_make(RtFont* f, int c)
{
    f->g[c].done = 1; if (!f->t->ok || c < 32) return;
    int g = ttf_glyph(f->t, c >= 128 && c < 160 ? k_cp1252[c - 128] : (uint32_t)c), w = (int)lroundf((float)ttf_adv(f->t, g) * f->sx); if (w < 1) w = 1;
    f->g[c].w = w;
    static Out o; o.n = 0; o.sx = f->sx; o.capy = f->cap; o.xhy = f->xh; o.cap = f->t->cap * (float)f->t->upem; o.xh = f->t->xh * (float)f->t->upem;
    float m[6] = { 1, 0, f->it ? .2f : 0, 1, 0, 0 }; outline(f->t, &o, g, m, 0); if (!o.n) return;
    int pad = 2 + f->h / 3, bw = w + 2 * pad, h = f->h; enum { SUB = 8 };
    float* cov = (float*)calloc((size_t)bw * (size_t)h, sizeof(float)); uint8_t* px = (uint8_t*)calloc((size_t)bw, (size_t)h); if (!cov || !px) { free(cov); free(px); return; }
    for (int y = 0; y < h * SUB; ++y) {            /* non-zero winding, exact in x */
        float fy = (float)f->base - ((float)y + .5f) / SUB; struct { float x; int d; } cr[128]; int n = 0;
        for (int i = 0; i < o.n && n < 128; ++i) { const Seg* s = &o.s[i]; int up = s->y1 > s->y0; if (up ? fy >= s->y0 && fy < s->y1 : fy >= s->y1 && fy < s->y0) { cr[n].x = s->x0 + (fy - s->y0) * (s->x1 - s->x0) / (s->y1 - s->y0) + (float)pad; cr[n++].d = up ? 1 : -1; } }
        for (int i = 1; i < n; ++i) for (int j = i; j > 0 && cr[j].x < cr[j - 1].x; --j) { float tx = cr[j].x; int td = cr[j].d; cr[j] = cr[j - 1]; cr[j - 1].x = tx; cr[j - 1].d = td; }
        for (int i = 0, wn = 0; i + 1 < n; ++i) {
            wn += cr[i].d; if (!wn) continue;
            float a = cr[i].x < 0 ? 0 : cr[i].x, b = cr[i + 1].x > (float)bw ? (float)bw : cr[i + 1].x;
            for (int x = (int)a; x < bw && (float)x < b; ++x) { float l = a > (float)x ? a : (float)x, r = b < (float)(x + 1) ? b : (float)(x + 1); if (r > l) cov[y / SUB * bw + x] += (r - l) / SUB; }
        }
    }
    for (int y = 0; y < h; ++y) for (int x = 0; x < bw; ++x) {
        float v = cov[y * bw + x]; const float T = .5f; int on = v >= T;
        if (!on && v >= .22f) {                    /* a thin stroke that falls between two pixels must not vanish */
            float u = y ? cov[(y - 1) * bw + x] : 0, d = y + 1 < h ? cov[(y + 1) * bw + x] : 0, l = x ? cov[y * bw + x - 1] : 0, r = x + 1 < bw ? cov[y * bw + x + 1] : 0;
            on = (d < T && u < T && v + d >= .6f && (v > d || (v == d))) || (u < T && d < T && v + u >= .6f && v > u)
              || (r < T && l < T && v + r >= .6f && v >= r) || (l < T && r < T && v + l >= .6f && v > l);
        }
        px[y * bw + x] = (uint8_t)on;
    }
    if (f->synth) { int k = 1 + h / 24; for (int y = 0; y < h; ++y) for (int x = bw - 1; x > 0; --x) for (int i = 1; i <= k && i <= x; ++i) if (px[y * bw + x - i]) { px[y * bw + x] = 1; break; } }
    free(cov); f->g[c].px = px; f->g[c].bw = bw; f->g[c].x0 = -pad;
}
int rt_font_height(const RtFont* f) { return f->h; }
int rt_font_draw(RtFont* f, const uint8_t* s, int n, int extra, int x, int y, void (*set)(void*, int, int), void* u)   /* returns the width; set = NULL: only measure */
{
    int x0 = x;
    for (int i = 0; i < n; ++i) {
        int c = s[i]; if (!f->g[c].done) glyph_make(f, c);
        if (set && f->g[c].px) for (int j = 0; j < f->h; ++j) for (int k = 0; k < f->g[c].bw; ++k) if (f->g[c].px[j * f->g[c].bw + k]) set(u, x + f->g[c].x0 + k, y + j);
        x += f->g[c].w + extra;
    }
    if (set && f->ul) for (int k = x0; k < x; ++k) set(u, k, y + f->base + 1 < y + f->h ? y + f->base + 1 : y + f->h - 1);
    return x - x0;
}

/* ---------------- GDI objects ---------------- */
enum { O_FREE, O_FONT, O_DIB, O_DC };
typedef struct { int kind; RtFont* font; uint32_t mem, stride, cur_font, cur_bmp, fg, bk, extra; int w, h, bpp, flip, opaque; } Obj;
#define OBJ_BASE 0x7D200000u
static Obj g_obj[256];
static Obj* obj(uint32_t h, int kind) { uint32_t i = (h - OBJ_BASE) / 16u; return h >= OBJ_BASE && i < 256 && !(h & 15) && g_obj[i].kind == kind ? &g_obj[i] : NULL; }
static uint32_t obj_new(int kind) { for (uint32_t i = 1; i < 256; ++i) if (!g_obj[i].kind) { memset(&g_obj[i], 0, sizeof g_obj[i]); g_obj[i].kind = kind; return OBJ_BASE + 16u * i; } fprintf(stderr, "[font] out of GDI objects\n"); return 0; }
static uint32_t def_font(void) { static uint32_t h; if (!h && (h = obj_new(O_FONT)) != 0) obj(h, O_FONT)->font = rt_font_new(16, 7, 1, 0, 0); return h; }
static uint32_t def_bmp(void) { static uint32_t h; if (!h) h = obj_new(O_DIB); return h; }

uint32_t rt_gdi_CreateFontA(CPU* c)
{
    uint32_t h = obj_new(O_FONT); Obj* o = obj(h, O_FONT); if (!o) return 0;
    o->font = rt_font_new((int32_t)IARG(c, 0), (int32_t)IARG(c, 1), IARG(c, 4) >= 600, IARG(c, 5) != 0, IARG(c, 6) != 0);
    if (!o->font) { o->kind = O_FREE; return 0; }
    return h;
}
uint32_t rt_gdi_CreateCompatibleDC(CPU* c) { (void)c; uint32_t h = obj_new(O_DC), f = def_font(), b = def_bmp(); Obj* o = obj(h, O_DC); if (o) { o->cur_font = f; o->cur_bmp = b; o->bk = 0xFFFFFF; o->opaque = 1; } return h; }
uint32_t rt_gdi_CreateDIBSection(CPU* c)           /* (hdc, bitmapinfo, usage, ppvBits, section, offset): zero-filled pixel memory */
{
    uint32_t bi = IARG(c, 1), pp = IARG(c, 3); int32_t w = (int32_t)LD32(bi + 4), h = (int32_t)LD32(bi + 8); uint32_t bpp = LD16(bi + 14); int flip = h > 0;
    if (h < 0) h = -h;
    uint32_t stride = (((uint32_t)w * bpp + 31u) / 32u) * 4u, size = stride * (uint32_t)h, p = rt_malloc(size ? size : 4u), o = p ? obj_new(O_DIB) : 0; Obj* b = obj(o, O_DIB);
    if (!b) { if (p) rt_free(p); if (pp) ST32(pp, 0); return 0; }
    memset(g_mem + p, 0, size); b->mem = p; b->stride = stride; b->w = w; b->h = h; b->bpp = (int)bpp; b->flip = flip;
    if (pp) ST32(pp, p);
    return o;
}
uint32_t rt_gdi_SelectObject(CPU* c)
{
    Obj* d = obj(IARG(c, 0), O_DC); uint32_t h = IARG(c, 1), old;
    if (d && obj(h, O_FONT)) { old = d->cur_font; d->cur_font = h; return old; }
    if (d && obj(h, O_DIB)) { old = d->cur_bmp; d->cur_bmp = h; return old; }
    return 0x7D1FFFF0u;                            /* pens and brushes are not modelled: Rectangle clears to black */
}
uint32_t rt_gdi_DeleteObject(CPU* c)
{
    uint32_t h = IARG(c, 0); Obj* o = obj(h, O_FONT); if (!o) o = obj(h, O_DIB);
    if (!o || h == def_font() || h == def_bmp()) return 1;
    for (int i = 0; i < 256; ++i) if (g_obj[i].kind == O_DC && (g_obj[i].cur_font == h || g_obj[i].cur_bmp == h)) return 0;      /* still selected, as in Windows */
    if (o->kind == O_FONT) rt_font_free(o->font); else if (o->mem) rt_free(o->mem);
    o->kind = O_FREE; return 1;
}
uint32_t rt_gdi_DeleteDC(CPU* c) { Obj* d = obj(IARG(c, 0), O_DC); if (d) d->kind = O_FREE; return 1; }
uint32_t rt_gdi_SetTextColor(CPU* c) { Obj* d = obj(IARG(c, 0), O_DC); uint32_t o = 0; if (d) { o = d->fg; d->fg = IARG(c, 1); } return o; }
uint32_t rt_gdi_SetBkColor(CPU* c) { Obj* d = obj(IARG(c, 0), O_DC); uint32_t o = 0xFFFFFF; if (d) { o = d->bk; d->bk = IARG(c, 1); } return o; }
uint32_t rt_gdi_SetBkMode(CPU* c) { Obj* d = obj(IARG(c, 0), O_DC); int o = 1; if (d) { o = d->opaque; d->opaque = IARG(c, 1) == 2; } return o ? 2 : 1; }
uint32_t rt_gdi_SetTextCharacterExtra(CPU* c) { Obj* d = obj(IARG(c, 0), O_DC); uint32_t o = 0; if (d) { o = d->extra; d->extra = IARG(c, 1); } return o; }
uint32_t rt_gdi_GetTextCharacterExtra(CPU* c) { Obj* d = obj(IARG(c, 0), O_DC); return d ? d->extra : 0; }
uint32_t rt_gdi_GetTextExtentPoint32A(CPU* c)
{
    Obj* d = obj(IARG(c, 0), O_DC), *f = d ? obj(d->cur_font, O_FONT) : NULL; uint32_t p = IARG(c, 3); int n = (int32_t)IARG(c, 2);
    ST32(p, 0); ST32(p + 4, 0); if (!f) return 0;
    ST32(p, (uint32_t)rt_font_draw(f->font, g_mem + IARG(c, 1), n, (int32_t)d->extra, 0, 0, NULL, NULL)); ST32(p + 4, (uint32_t)rt_font_height(f->font)); return 1;
}
typedef struct { const Obj* b; uint32_t v; } Pen;
static uint32_t pixel(const Obj* b, uint32_t rgb)  /* COLORREF 0x00BBGGRR */
{
    uint32_t r = rgb & 255, g = rgb >> 8 & 255, bl = rgb >> 16 & 255;
    return b->bpp == 16 ? (r >> 3) << 10 | (g >> 3) << 5 | bl >> 3 : r << 16 | g << 8 | bl;
}
static void put(void* u, int x, int y)
{
    const Pen* p = (const Pen*)u; const Obj* b = p->b; if (x < 0 || y < 0 || x >= b->w || y >= b->h || !b->mem) return;
    uint32_t a = b->mem + (uint32_t)(b->flip ? b->h - 1 - y : y) * b->stride;
    if (b->bpp == 16) { uint16_t v = (uint16_t)p->v; memcpy(g_mem + a + 2u * (uint32_t)x, &v, 2); } else if (b->bpp == 32) ST32(a + 4u * (uint32_t)x, p->v);
}
static void box(const Obj* b, int x0, int y0, int x1, int y1, uint32_t rgb)
{
    Pen p = { b, pixel(b, rgb) }; if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > b->w) x1 = b->w; if (y1 > b->h) y1 = b->h;
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) put(&p, x, y);
}
uint32_t rt_gdi_Rectangle(CPU* c)
{
    Obj* d = obj(IARG(c, 0), O_DC), *b = d ? obj(d->cur_bmp, O_DIB) : NULL; if (!b) return 0;
    box(b, (int32_t)IARG(c, 1), (int32_t)IARG(c, 2), (int32_t)IARG(c, 3), (int32_t)IARG(c, 4), 0); return 1;
}
uint32_t rt_gdi_TextOutA(CPU* c)                   /* (hdc, x, y, text, n) */
{
    Obj* d = obj(IARG(c, 0), O_DC), *b = d ? obj(d->cur_bmp, O_DIB) : NULL, *f = d ? obj(d->cur_font, O_FONT) : NULL; if (!b || !f) return 0;
    int x = (int32_t)IARG(c, 1), y = (int32_t)IARG(c, 2), n = (int32_t)IARG(c, 4); const uint8_t* s = g_mem + IARG(c, 3);
    if (d->opaque) box(b, x, y, x + rt_font_draw(f->font, s, n, (int32_t)d->extra, x, y, NULL, NULL), y + rt_font_height(f->font), d->bk);
    Pen p = { b, pixel(b, d->fg) }; rt_font_draw(f->font, s, n, (int32_t)d->extra, x, y, put, &p); return 1;
}
