// Frame dumps (rt_gpu.h): one recorded batch with everything needed to draw it again elsewhere (the PC replayer
// tests/replay/rr_replay.c, the deko3d replayer on Switch). AVP2_DUMPFRAME=N writes rrdump_N_K.rrd for each flush K of
// frame N. A dump holds decoded game textures: it is the user's own data, keep it local.
// Layout (little endian; RrState / RrItem raw, identical on x86-64 and AArch64):
//   "RRD1" u32 ntg ntex nst nit
//   ntg x { i32 surf; u32 w h pitch bpp mask[4]; u32 has_px has_depth }
//   ntex x { i32 surf; u32 ver w h } then the ARGB texels of each texture in order
//   nst x RrState, nit x RrItem
//   per target: has_px ? ARGB before (w*h u32) and after; has_depth ? z before (w*h f32) and after
#include "rt_gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void wr(FILE* f, const void* p, size_t n) { if (n) fwrite(p, 1, n, f); }
static void wr32(FILE* f, uint32_t v) { wr(f, &v, 4); }

void rr_dump_write(const char* path, const RrFrame* fr, uint32_t* const* before, uint32_t* const* after)
{
    FILE* f = fopen(path, "wb"); if (!f) return;
    wr(f, "RRD1", 4); wr32(f, fr->ntg); wr32(f, fr->ntex); wr32(f, fr->nst); wr32(f, fr->nit);
    for (uint32_t k = 0; k < fr->ntg; ++k) {
        const RrTarget* t = &fr->tg[k];
        wr32(f, (uint32_t)t->surf); wr32(f, t->w); wr32(f, t->h); wr32(f, t->pitch); wr32(f, t->bpp);
        for (int c = 0; c < 4; ++c) wr32(f, t->mask[c]);
        wr32(f, t->px && before[k] && after[k]); wr32(f, t->depth && before[k] && after[k]);
    }
    for (uint32_t k = 0; k < fr->ntex; ++k) { const RrTex* t = &fr->tex[k]; wr32(f, (uint32_t)t->surf); wr32(f, t->ver); wr32(f, t->w); wr32(f, t->h); }
    for (uint32_t k = 0; k < fr->ntex; ++k) wr(f, fr->tex[k].argb, 4u * fr->tex[k].w * fr->tex[k].h);
    wr(f, fr->st, sizeof(RrState) * fr->nst);
    wr(f, fr->it, sizeof(RrItem) * fr->nit);
    for (uint32_t k = 0; k < fr->ntg; ++k) {
        const RrTarget* t = &fr->tg[k]; size_t n = (size_t)t->w * t->h;
        if (t->px && before[k] && after[k]) { wr(f, before[k], 4 * n); wr(f, after[k], 4 * n); }
        if (t->depth && before[k] && after[k]) { wr(f, before[k], 4 * n); wr(f, after[k], 4 * n); }
    }
    fclose(f);
}

/* Reading: the whole file is one blob; pointers are set into it. Colour targets become 32-bit buffers holding the
   "before" pixels (masks kept when the original was 32-bit, else plain X8R8G8B8), ready to be drawn into.
   Z buffers likewise: depth holds the values from before the batch, after[k] (as floats) those after it. */
int rr_dump_read(const char* path, RrDump* d)
{
    memset(d, 0, sizeof *d);
    FILE* f = fopen(path, "rb"); if (!f) return -1;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* b = (uint8_t*)malloc((size_t)n); if (!b) { fclose(f); return -2; }
    for (size_t at = 0; at < (size_t)n;) {   /* 1 MB at a time: one huge fread crashed the Switch emulator */
        size_t want = (size_t)n - at < (1u << 20) ? (size_t)n - at : (1u << 20), got = fread(b + at, 1, want, f);
        if (!got) { fclose(f); free(b); return -2; }
        at += got;
    }
    fclose(f);
    if (n < 20 || memcmp(b, "RRD1", 4)) { free(b); return -3; }
    const uint8_t* p = b + 4; const uint8_t* e = b + n;
#define RD32() (p += 4, p - 4 <= e - 4 ? *(const uint32_t*)(p - 4) : 0u)
    uint32_t ntg = RD32(), ntex = RD32(), nst = RD32(), nit = RD32();
    if (ntg > 64) { free(b); return -4; }
    RrTarget* tg = (RrTarget*)calloc(ntg ? ntg : 1, sizeof(RrTarget)); uint32_t hp[64], hd[64];
    for (uint32_t k = 0; k < ntg; ++k) {
        RrTarget* t = &tg[k];
        t->surf = (int)RD32(); t->w = RD32(); t->h = RD32(); t->pitch = RD32(); t->bpp = RD32();
        for (int c = 0; c < 4; ++c) t->mask[c] = RD32();
        hp[k] = RD32(); hd[k] = RD32();
    }
    RrTex* tex = (RrTex*)calloc(ntex ? ntex : 1, sizeof(RrTex));
    for (uint32_t k = 0; k < ntex; ++k) { tex[k].surf = (int)RD32(); tex[k].ver = RD32(); tex[k].w = RD32(); tex[k].h = RD32(); }
    for (uint32_t k = 0; k < ntex; ++k) { tex[k].argb = (const uint32_t*)p; p += 4u * tex[k].w * tex[k].h; }
    const RrState* st = (const RrState*)p; p += sizeof(RrState) * nst;
    const RrItem* it = (const RrItem*)p; p += sizeof(RrItem) * nit;
    for (uint32_t k = 0; k < ntg; ++k) {
        RrTarget* t = &tg[k]; size_t px = (size_t)t->w * t->h;
        if (hp[k]) {
            uint32_t* buf = (uint32_t*)malloc(4 * px); if (!buf) { free(b); free(tg); free(tex); return -6; } memcpy(buf, p, 4 * px);
            d->before[k] = (uint32_t*)p; d->after[k] = (uint32_t*)(p + 4 * px); p += 8 * px;
            if (t->bpp != 4) { t->mask[0] = 0xFF0000u; t->mask[1] = 0xFF00u; t->mask[2] = 0xFFu; t->mask[3] = 0; }
            t->bpp = 4; t->pitch = 4 * t->w; t->px = (uint8_t*)buf;
        } else t->px = NULL;
        if (hd[k]) { float* z = (float*)malloc(4 * px); if (!z) { free(b); free(tg); free(tex); return -6; } memcpy(z, p, 4 * px); d->before[k] = (uint32_t*)p; d->after[k] = (uint32_t*)(p + 4 * px); p += 8 * px; t->depth = z; }
        else t->depth = NULL;
        if (!hp[k] && !hd[k] && t->mask[0]) { /* a colour target without pixels in the dump: draw into scratch */
            t->bpp = 4; t->pitch = 4 * t->w; t->px = (uint8_t*)calloc(px, 4);
        }
    }
#undef RD32
    if (p > e) { free(b); free(tg); free(tex); return -5; }
    d->f.tg = tg; d->f.ntg = ntg; d->f.tex = tex; d->f.ntex = ntex; d->f.st = st; d->f.nst = nst; d->f.it = it; d->f.nit = nit;
    d->blob = b;
    return 0;
}
void rr_dump_free(RrDump* d)
{
    RrTarget* tg = (RrTarget*)d->f.tg;
    for (uint32_t k = 0; k < d->f.ntg; ++k) { free(tg[k].px); free(tg[k].depth); }
    free((void*)d->f.tg); free((void*)d->f.tex); free(d->blob);
    memset(d, 0, sizeof *d);
}
