// deko3d drawing backend for the recorded frames of runtime/rt_raster.c (see runtime/rt_gpu.h): the Switch counterpart
// of rt_swr.c. Each render target and z buffer the engine draws into gets a GPU image (BGRA8 / ZF32); the CPU copy
// (RrTarget.px / .depth) and the GPU image are kept in step lazily: a target is uploaded before it is drawn into when the
// CPU changed it (cpu_wrote), and read back only when the CPU is about to read or write it (sync_to_cpu). Textures are
// uploaded once per (surface, version) and cached. Triangles are drawn in order with one shader pair
// (shaders/rr_vsh.glsl, rr_fsh.glsl) driven by a uniform block per recorded state; blending, depth test and the clip
// rectangle are fixed-function. Culling is done here with rt_swr.c's rule, so both backends drop the same triangles.
//
// Use: rr_deko3d_init(device, queue, "romfs:/shaders") once, then point rr_backend at &rr_deko3d.
// CPU/GPU overlap: command memory and the data ring are split in two slots; a flush is submitted with a fence and the
// next one records into the other slot, waiting only if that slot's previous batch is still running. Textures used by
// the batch in flight are not evicted (or replaced) without waiting for it; each batch starts with a full barrier so its
// uploads land after the previous batch's draws. A CPU read of a target (sync_to_cpu) still waits for everything.
// Lines are 1-pixel GPU lines (rt_swr.c uses a DDA).
#include "rt_gpu.h"
#include <deko3d.h>
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define GT_MAX 16384                 /* surface indices (rt_ddraw.c MAX_SURF) */
#define DESC_IMAGES 4096
#define DESC_SAMPLERS 256
#define DATA_SIZE (48u << 20)         /* per-slot ring: vertices, uniforms, staging (two slots) */
#define VTX_SIZE (16u << 20)          /* per-slot vertex memory, see g_vpos */
#define CMD_SIZE (8u << 20)
#define CODE_SIZE (256u << 10)
#define IMG_SIZE (512u << 20)
uint32_t rr_deko3d_nrun, rr_deko3d_nubo;   /* draw groups and uniform blocks written since the last log line */
#define UBO_SIZE 768u                 /* sizeof(Ubo) rounded to DK_UNIFORM_BUF_ALIGNMENT */

static DkDevice g_dev; static DkQueue g_q; static DkCmdBuf g_cb;
static DkMemBlock g_cmdmem, g_data, g_vtx, g_code, g_img, g_desc;
static DkShader g_vsh, g_fsh, g_fshck;   /* g_fshck: states with a colour key */ static uint32_t g_codeoff;
static DkShader g_fshf[3];            /* fast paths: rrf0 clears, rrf1 texture x colour, rrf2 + a second texture */
int rr_deko3d_fast;                   /* 1: use them where fast_of() allows; 0: the general shader for everything */
/* GPU time per batch: two timestamps per slot, read once the slot's fence has passed */
static DkMemBlock g_rep; static int g_repset[2]; static uint64_t g_gpu_ts;
static void gpu_time(int s)
{
    if (!g_repset[s]) return;
    const volatile uint64_t* r = (const volatile uint64_t*)((uint8_t*)dkMemBlockGetCpuAddr(g_rep) + 256 * s);   /* { value, timestamp } twice */
    if (r[3] > r[1]) g_gpu_ts += r[3] - r[1];
    g_repset[s] = 0;
}
uint64_t rr_deko3d_gpu_ns(void) { uint64_t n = dkTimestampToNs(g_gpu_ts); g_gpu_ts = 0; return n; }   /* finished batches since the last call */
static uint32_t g_ring;               /* bytes used in the current slot of g_data */
/* Vertices: every batch takes the next piece of its slot's vertex memory, so an address comes back only after 16 MB of
   other vertices. deko3d has no command that invalidates the GPU's vertex cache (its barriers and queue flushes cover the
   texture, shader, descriptor and L2 caches): with the same addresses reused every other batch, a frame with few vertices
   could be drawn with corners of an older frame (stray triangles on the loading screen, hardware only). */
static uint32_t g_vpos[2];
static int g_slot;                    /* slot being recorded (0/1): data ring half and command memory half */
static DkFence g_fence[2]; static int g_inflight[2];
static uint64_t g_t_wait, g_t_run; static uint32_t g_nflush; uint32_t rr_deko3d_nwait[4];   /* full waits: 0 readback, 1 ring full, 2 evict, 3 fence (slot) */   /* timing for rr_deko3d_stats */
static uint32_t g_serial = 1;         /* batch counter: textures used by the running batch are not evicted */
const char* rr_deko3d_fsh = "rr_fsh";  /* fragment shader file name (debugging) */
int rr_deko3d_maxruns = -1;           /* debugging: draw only the first N runs of a flush (-1: all) */
int rr_deko3d_dbg;                     /* debugging (replay app), before every draw: 1 = primitive barrier + cache invalidates, 2 = fragment barrier. (Not DkBarrier_Full: one GPFIFO entry each, the queue holds 2048) */
int rr_deko3d_log;                    /* 1: a line per flush on stderr */
void (*rr_deko3d_trace)(const char*); /* debugging checkpoints, when set */
#define TR(s) do { if (rr_deko3d_trace) rr_deko3d_trace(s); } while (0)

/* ---------------- memory ---------------- */
/* ring offsets are absolute in g_data (slot base included) */
static uint8_t* data_cpu(uint32_t off) { return (uint8_t*)dkMemBlockGetCpuAddr(g_data) + off; }
static DkGpuAddr data_gpu(uint32_t off) { return dkMemBlockGetGpuAddr(g_data) + off; }
static void submit_wait(void)         /* run what is recorded and wait for the GPU to be idle */
{
    TR("submit_wait");
    uint64_t t0 = armGetSystemTick();
    dkQueueSubmitCommands(g_q, dkCmdBufFinishList(g_cb));
    dkQueueWaitIdle(g_q);
    g_t_wait += armGetSystemTick() - t0;
    for (int s = 0; s < 2; ++s) if (g_inflight[s]) { gpu_time(s); g_inflight[s] = 0; }
    dkCmdBufClear(g_cb); dkCmdBufAddMemory(g_cb, g_cmdmem, (uint32_t)g_slot * CMD_SIZE, CMD_SIZE);
    g_ring = 0;
}
static void wait_slot(int s)
{
    if (!g_inflight[s]) return;
    rr_deko3d_nwait[3]++;
    uint64_t t0 = armGetSystemTick();
    dkFenceWait(&g_fence[s], -1);
    g_t_wait += armGetSystemTick() - t0;
    g_inflight[s] = 0; gpu_time(s);
}
static void submit_async(void)        /* run what is recorded without waiting; record on into the other slot */
{
    TR("submit_async");
    dkCmdBufSignalFence(g_cb, &g_fence[g_slot], true);   /* true: signal once all previous work has finished (false = when the command processor gets there, while late fragment warps still read this slot's ring data: random 4x8 garbage blocks on hardware) */
    dkQueueSubmitCommands(g_q, dkCmdBufFinishList(g_cb));
    dkQueueFlush(g_q);
    g_inflight[g_slot] = 1;
    g_slot ^= 1;
    wait_slot(g_slot);
    dkCmdBufClear(g_cb); dkCmdBufAddMemory(g_cb, g_cmdmem, (uint32_t)g_slot * CMD_SIZE, CMD_SIZE);
    g_ring = 0;
}
void rr_deko3d_stats(uint64_t* run_ns, uint64_t* wait_ns, uint32_t* flushes)   /* since the last call */
{
    *run_ns = armTicksToNs(g_t_run); *wait_ns = armTicksToNs(g_t_wait); *flushes = g_nflush;
    g_t_run = g_t_wait = 0; g_nflush = 0;
}
/* ring allocation; when full, runs what is recorded so far and starts over (only between independent commands) */
static uint32_t ring_alloc(uint32_t size, uint32_t align)
{
    uint32_t off = (g_ring + align - 1) & ~(align - 1);
    if (off + size > DATA_SIZE) { rr_deko3d_nwait[1]++; submit_wait(); off = 0; }
    if (size > DATA_SIZE) { fprintf(stderr, "[deko3d] allocation of %u bytes too large\n", size); abort(); }
    g_ring = off + size;
    return (uint32_t)g_slot * DATA_SIZE + off;
}
/* image memory: first fit over a free list */
typedef struct { uint32_t off, size; } Blk;
static Blk g_free[4096]; static int g_nfree;
static int evict_one(void);
static uint32_t img_alloc(uint32_t size, uint32_t align)
{
    for (;;) {
        for (int i = 0; i < g_nfree; ++i) {
            uint32_t a = (g_free[i].off + align - 1) & ~(align - 1), end = g_free[i].off + g_free[i].size;
            if (a + size > end) continue;
            uint32_t pre = a - g_free[i].off, post = end - (a + size);
            if (pre && post && g_nfree < 4096) { memmove(&g_free[i + 1], &g_free[i], sizeof(Blk) * (size_t)(g_nfree - i)); g_nfree++; g_free[i].size = pre; g_free[i + 1].off = a + size; g_free[i + 1].size = post; }
            else if (pre) g_free[i].size = pre;
            else if (post) { g_free[i].off = a + size; g_free[i].size = post; }
            else { memmove(&g_free[i], &g_free[i + 1], sizeof(Blk) * (size_t)(g_nfree - i - 1)); g_nfree--; }
            return a;
        }
        if (!evict_one()) { fprintf(stderr, "[deko3d] out of image memory (%u bytes)\n", size); abort(); }
    }
}
static void img_free(uint32_t off, uint32_t size)
{
    int i = 0;
    while (i < g_nfree && g_free[i].off < off) ++i;
    if (g_nfree < 4096) { memmove(&g_free[i + 1], &g_free[i], sizeof(Blk) * (size_t)(g_nfree - i)); g_nfree++; }
    g_free[i].off = off; g_free[i].size = size;
    if (i + 1 < g_nfree && g_free[i].off + g_free[i].size == g_free[i + 1].off) { g_free[i].size += g_free[i + 1].size; memmove(&g_free[i + 1], &g_free[i + 2], sizeof(Blk) * (size_t)(g_nfree - i - 2)); g_nfree--; }
    if (i > 0 && g_free[i - 1].off + g_free[i - 1].size == g_free[i].off) { g_free[i - 1].size += g_free[i].size; memmove(&g_free[i], &g_free[i + 1], sizeof(Blk) * (size_t)(g_nfree - i - 1)); g_nfree--; }
}
static int make_image(DkImage* img, uint32_t* off, uint32_t* size, DkImageFormat fmt, uint32_t flags, uint32_t w, uint32_t h, uint32_t mips)
{
    DkImageLayoutMaker m; dkImageLayoutMakerDefaults(&m, g_dev);
    m.flags = flags; m.format = fmt; m.dimensions[0] = w; m.dimensions[1] = h; m.mipLevels = mips;
    DkImageLayout lay; dkImageLayoutInitialize(&lay, &m);
    *size = (uint32_t)dkImageLayoutGetSize(&lay);
    *off = img_alloc(*size, dkImageLayoutGetAlignment(&lay));
    dkImageInitialize(img, &lay, g_img, *off);
    return 1;
}

/* ---------------- render targets ---------------- */
typedef struct {
    int have, isz;                    /* isz: z buffer */
    uint32_t w, h, pitch, bpp, mask[4];
    uint8_t* px; float* depth;        /* the CPU copy, as the last frame named it */
    DkImage img; uint32_t off, size;
    int gpu_valid, cpu_valid;         /* which copies hold the current contents */
} GTg;
static GTg g_tg[GT_MAX];
static int sh_of(uint32_t m) { return m ? __builtin_ctz(m) : 0; }
static int nb_of(uint32_t m) { return __builtin_popcount(m); }
static uint32_t ld_px(const GTg* g, uint32_t x, uint32_t y)
{
    const uint8_t* p = g->px + y * g->pitch + x * g->bpp;
    switch (g->bpp) { case 1: return p[0]; case 2: return p[0] | (uint32_t)p[1] << 8; case 3: return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; default: { uint32_t v; memcpy(&v, p, 4); return v; } }
}
static void st_px(const GTg* g, uint32_t x, uint32_t y, uint32_t v)
{
    uint8_t* p = g->px + y * g->pitch + x * g->bpp;
    switch (g->bpp) { case 1: p[0] = (uint8_t)v; break; case 2: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); break; case 3: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break; default: memcpy(p, &v, 4); break; }
}
static uint32_t to_argb(const GTg* g, uint32_t v)
{
    static const int dst[4] = { 16, 8, 0, 24 };
    uint32_t o = 0;
    for (int c = 0; c < 4; ++c) {
        uint32_t m = g->mask[c], nb = (uint32_t)nb_of(m);
        uint32_t x = !nb ? (c == 3 ? 255u : 0u) : nb >= 8 ? ((v & m) >> sh_of(m)) >> (nb - 8) : ((v & m) >> sh_of(m)) * 255u / ((1u << nb) - 1u);
        o |= x << dst[c];
    }
    return o;
}
static uint32_t from_argb(const GTg* g, uint32_t argb)
{
    static const int src[4] = { 16, 8, 0, 24 };
    uint32_t o = 0;
    for (int c = 0; c < 4; ++c) {
        uint32_t m = g->mask[c], nb = (uint32_t)nb_of(m); if (!nb) continue;
        uint32_t v = (argb >> src[c]) & 255u;
        v = nb >= 8 ? v << (nb - 8) : (v * ((1u << nb) - 1u) + 127u) / 255u;
        o |= (v << sh_of(m)) & m;
    }
    return o;
}
static int fast32(const GTg* g) { return g->bpp == 4 && g->mask[0] == 0xFF0000u && g->mask[1] == 0xFF00u && g->mask[2] == 0xFFu; }
static void tg_upload(GTg* g)
{
    uint32_t n = g->w * g->h, off = ring_alloc(4 * n, 256);
    uint32_t* s = (uint32_t*)data_cpu(off);
    if (g->isz) memcpy(s, g->depth, 4 * n);
    else if (fast32(g)) { uint32_t a = g->mask[3] ? 0 : 0xFF000000u; for (uint32_t y = 0; y < g->h; ++y) { const uint32_t* r = (const uint32_t*)(g->px + y * g->pitch); for (uint32_t x = 0; x < g->w; ++x) s[y * g->w + x] = r[x] | a; } }
    else for (uint32_t y = 0; y < g->h; ++y) for (uint32_t x = 0; x < g->w; ++x) s[y * g->w + x] = to_argb(g, ld_px(g, x, y));
    DkCopyBuf src = { data_gpu(off), 0, 0 };
    DkImageView v; dkImageViewDefaults(&v, &g->img);
    DkImageRect r = { 0, 0, 0, g->w, g->h, 1 };
    dkCmdBufCopyBufferToImage(g_cb, &src, &v, &r, 0);
    g->gpu_valid = 1;
}
/* who makes the CPU wait for the GPU: surface + guest address of the last indirect call (the Lock/Blt call site), per log interval */
extern uint32_t rt_last_site __attribute__((weak));
static struct { int surf, isz; uint32_t site, n; } g_rb[8]; static int g_nrb;
static void readback_note(int surf, int isz)
{
    uint32_t site = &rt_last_site ? rt_last_site : 0;
    for (int i = 0; i < g_nrb; ++i) if (g_rb[i].surf == surf && g_rb[i].site == site) { g_rb[i].n++; return; }
    if (g_nrb < 8) { g_rb[g_nrb].surf = surf; g_rb[g_nrb].isz = isz; g_rb[g_nrb].site = site; g_rb[g_nrb++].n = 1; }
}
void rr_deko3d_log_readbacks(void)
{
    for (int i = 0; i < g_nrb; ++i) fprintf(stderr, "[switch]   readback: %u x surface %d (%ux%u%s), guest call site 0x%08x\n", g_rb[i].n, g_rb[i].surf, g_tg[g_rb[i].surf].w, g_tg[g_rb[i].surf].h, g_rb[i].isz ? ", z buffer" : "", g_rb[i].site);
    g_nrb = 0;
}
static void tg_download(GTg* g)
{
    readback_note((int)(g - g_tg), g->isz);
    rr_deko3d_nwait[0]++;
    uint32_t n = g->w * g->h, off = ring_alloc(4 * n, 256);
    DkCopyBuf dst = { data_gpu(off), 0, 0 };
    DkImageView v; dkImageViewDefaults(&v, &g->img);
    DkImageRect r = { 0, 0, 0, g->w, g->h, 1 };
    dkCmdBufBarrier(g_cb, DkBarrier_Full, 0);
    dkCmdBufCopyImageToBuffer(g_cb, &v, &r, &dst, 0);
    submit_wait();                    /* also resets the ring: the copy is read right below, before anything else allocates */
    const uint32_t* s = (const uint32_t*)data_cpu(off);
    if (g->isz) memcpy(g->depth, s, 4 * n);
    else if (fast32(g)) { uint32_t a = g->mask[3] ? 0 : 0xFF000000u; for (uint32_t y = 0; y < g->h; ++y) { uint32_t* row = (uint32_t*)(g->px + y * g->pitch); for (uint32_t x = 0; x < g->w; ++x) row[x] = s[y * g->w + x] | a; } }
    else for (uint32_t y = 0; y < g->h; ++y) for (uint32_t x = 0; x < g->w; ++x) st_px(g, x, y, from_argb(g, s[y * g->w + x]));
    g->cpu_valid = 1;
}
static GTg* tg_prepare(const RrTarget* t)
{
    if (t->surf <= 0 || t->surf >= GT_MAX) return NULL;
    GTg* g = &g_tg[t->surf]; int isz = t->depth != NULL;
    if (!t->px && !t->depth) return NULL;
    if (g->have && (g->w != t->w || g->h != t->h || g->isz != isz)) { img_free(g->off, g->size); g->have = 0; }
    if (!g->have) {
        make_image(&g->img, &g->off, &g->size, isz ? DkImageFormat_ZF32 : DkImageFormat_BGRA8_Unorm, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine, t->w, t->h, 1);
        g->have = 1; g->isz = isz; g->w = t->w; g->h = t->h; g->gpu_valid = 0; g->cpu_valid = 1;
    }
    g->pitch = t->pitch; g->bpp = t->bpp; memcpy(g->mask, t->mask, sizeof g->mask); g->px = t->px; g->depth = t->depth;
    if (!g->gpu_valid) tg_upload(g);
    return g;
}

/* ---------------- textures ---------------- */
typedef struct {
    int used, surf, desc, orphan; uint32_t nlv, w, h, ver[16], last;
    DkImage img; uint32_t off, size;
} GTex;
#define TEX_MAX 4096
static GTex g_texs[TEX_MAX];
static int g_surf_tex[GT_MAX];        /* surface -> cached texture index + 1 (its level-0 surface) */
static int g_freedesc[DESC_IMAGES], g_nfreedesc;
static void tex_drop(int i)
{
    GTex* t = &g_texs[i];
    img_free(t->off, t->size); g_freedesc[g_nfreedesc++] = t->desc;
    if (g_surf_tex[t->surf] == i + 1) g_surf_tex[t->surf] = 0;
    t->used = 0;
}
/* old versions of changed textures that a batch still used: freed as soon as no batch does (they used to stay until the cache
   was full, and then every new texture searched the whole table for one to evict) */
static int g_orph[TEX_MAX], g_norph;
static void free_orphans(void)
{
    int n = 0;
    for (int k = 0; k < g_norph; ++k) {
        GTex* t = &g_texs[g_orph[k]];
        if (!t->used || !t->orphan) continue;                                  /* evicted meanwhile */
        if (t->last + 1 < g_serial) tex_drop(g_orph[k]); else g_orph[n++] = g_orph[k];
    }
    g_norph = n;
}
static int evict_one(void)            /* the least recently used texture not needed by the batch being recorded */
{
    int best = -1;
    for (int i = 0; i < TEX_MAX; ++i) if (g_texs[i].used && g_texs[i].last != g_serial && (best < 0 || g_texs[i].last < g_texs[best].last)) best = i;
    if (best < 0) return 0;
    if (g_texs[best].last + 1 >= g_serial) { rr_deko3d_nwait[2]++; wait_slot(g_slot ^ 1); }   /* the batch in flight may still sample it */
    tex_drop(best);
    return 1;
}
static int tex_prepare(const RrFrame* f, const RrStage* st)       /* image descriptor index of the stage's texture */
{
    const RrTex* l0 = &f->tex[st->lv[0]];
    if (l0->surf <= 0 || l0->surf >= GT_MAX) return -1;
    int nlv = st->nlv;
    for (int k = 1; k < nlv; ++k) { const RrTex* l = &f->tex[st->lv[k]]; if (l->w != (l0->w >> k ? l0->w >> k : 1) || l->h != (l0->h >> k ? l0->h >> k : 1)) { nlv = k; break; } }
    int ci = g_surf_tex[l0->surf] - 1;
    if (ci >= 0) {
        GTex* t = &g_texs[ci]; int same = t->nlv == (uint32_t)nlv && t->w == l0->w && t->h == l0->h;
        for (int k = 0; k < nlv && same; ++k) if (t->ver[k] != f->tex[st->lv[k]].ver) same = 0;
        if (same) { t->last = g_serial; return t->desc; }
        if (t->last + 1 < g_serial) tex_drop(ci);         /* not used by this batch nor the one in flight */
        else { g_surf_tex[l0->surf] = 0; if (g_norph < TEX_MAX) { t->orphan = 1; g_orph[g_norph++] = ci; } }  /* an older version is still used by this batch: keep it, the slot gets the new one */
    }
    int ni = -1;
    static int hint;                  /* search on from the last slot taken */
    for (int k = 0; k < TEX_MAX && g_nfreedesc; ++k) { int i = (hint + k) & (TEX_MAX - 1); if (!g_texs[i].used) { ni = i; hint = i + 1; break; } }
    if (ni < 0 || !g_nfreedesc) { if (!evict_one()) return -1; return tex_prepare(f, st); }
    GTex* t = &g_texs[ni];
    make_image(&t->img, &t->off, &t->size, DkImageFormat_BGRA8_Unorm, 0, l0->w, l0->h, (uint32_t)nlv);
    t->used = 1; t->orphan = 0; t->surf = l0->surf; t->nlv = (uint32_t)nlv; t->w = l0->w; t->h = l0->h; t->last = g_serial;
    t->desc = g_freedesc[--g_nfreedesc];
    for (int k = 0; k < nlv; ++k) {
        const RrTex* l = &f->tex[st->lv[k]];
        t->ver[k] = l->ver;
        uint32_t bytes = 4u * l->w * l->h, off = ring_alloc(bytes, 256);
        memcpy(data_cpu(off), l->argb, bytes);
        DkCopyBuf src = { data_gpu(off), 0, 0 };
        DkImageView v; dkImageViewDefaults(&v, &t->img); v.mipLevelOffset = (uint8_t)k; v.mipLevelCount = 1;
        DkImageRect r = { 0, 0, 0, l->w, l->h, 1 };
        dkCmdBufCopyBufferToImage(g_cb, &src, &v, &r, 0);
    }
    DkImageView v; dkImageViewDefaults(&v, &t->img);
    DkImageDescriptor d; dkImageDescriptorInitialize(&d, &v, false, false);
    memcpy((uint8_t*)dkMemBlockGetCpuAddr(g_desc) + 32u * (uint32_t)t->desc, &d, sizeof d);
    g_surf_tex[l0->surf] = ni + 1;
    return t->desc;
}
/* samplers: one descriptor per distinct (filters, addressing) */
static uint32_t g_smpkey[DESC_SAMPLERS]; static int g_nsmp;
static DkWrapMode wrap_of(int a) { return a == 2 ? DkWrapMode_MirroredRepeat : (a == 3 || a == 4) ? DkWrapMode_ClampToEdge : DkWrapMode_Repeat; }
static int sampler_of(const RrStage* st, int mips)
{
    uint32_t key = (uint32_t)(st->magf == 1) | (uint32_t)(st->minf == 1) << 1 | (uint32_t)(mips > 1 && st->mipf != 1) << 2 | (uint32_t)st->addru << 4 | (uint32_t)st->addrv << 8;
    for (int i = 0; i < g_nsmp; ++i) if (g_smpkey[i] == key) return i;
    if (g_nsmp == DESC_SAMPLERS) return 0;
    DkSampler s; dkSamplerDefaults(&s);
    s.magFilter = st->magf == 1 ? DkFilter_Nearest : DkFilter_Linear;
    s.minFilter = st->minf == 1 ? DkFilter_Nearest : DkFilter_Linear;
    s.mipFilter = (key & 4) ? DkMipFilter_Nearest : DkMipFilter_None;   /* rt_swr.c picks the nearest level for POINT and LINEAR */
    s.wrapMode[0] = wrap_of(st->addru); s.wrapMode[1] = wrap_of(st->addrv); s.wrapMode[2] = DkWrapMode_Repeat;
    DkSamplerDescriptor d; dkSamplerDescriptorInitialize(&d, &s);
    memcpy((uint8_t*)dkMemBlockGetCpuAddr(g_desc) + 32u * (DESC_IMAGES + (uint32_t)g_nsmp), &d, sizeof d);
    g_smpkey[g_nsmp] = key;
    return g_nsmp++;
}

/* ---------------- uniforms (layout of State in the shaders, std140) ---------------- */
typedef struct { int32_t a[4], b[4], c[4]; float d[4]; } UStage;
typedef struct { float tf[4], fogc[4], fogp[4], view[4]; int32_t f0[4], f1[4]; float clr[4]; UStage st[8]; } Ubo;
static void unp4(uint32_t p, float* o) { o[0] = (float)((p >> 16) & 255u) / 255.f; o[1] = (float)((p >> 8) & 255u) / 255.f; o[2] = (float)(p & 255u) / 255.f; o[3] = (float)(p >> 24) / 255.f; }
static void ubo_from_state(Ubo* u, const RrState* S, uint32_t w, uint32_t h)
{
    memset(u, 0, sizeof *u);
    unp4(S->tfactor, u->tf); unp4(S->fogcolor, u->fogc);
    u->fogp[0] = S->fstart; u->fogp[1] = S->fend; u->fogp[2] = S->fdens; u->fogp[3] = S->zbias;
    u->view[0] = (float)S->aref; u->view[2] = 1.f / (float)w; u->view[3] = 1.f / (float)h;
    u->f0[0] = S->nst; u->f0[1] = S->spec; u->f0[2] = S->fog; u->f0[3] = S->fogtable;
    u->f1[0] = S->atest; u->f1[1] = S->afunc; u->f1[2] = S->ckey; u->f1[3] = 0;
    for (int s = 0; s < S->nst && s < 8; ++s) {
        const RrStage* r = &S->st[s]; UStage* o = &u->st[s];
        o->a[0] = r->colorop; o->a[1] = r->ca1; o->a[2] = r->ca2; o->a[3] = r->alphaop;
        o->b[0] = r->aa1; o->b[1] = r->aa2; o->b[2] = r->tci; o->b[3] = r->nlv > 0;
        o->c[0] = r->has_ck; o->c[1] = r->addru; o->c[2] = r->addrv;
        o->d[0] = r->lodbias;
    }
}

/* ---------------- running a frame ---------------- */
typedef struct { int prim, state, clear; uint32_t first, count; } Run;   /* prim: DkPrimitive; clear: item index or -1 */
static Run* g_runs; static uint32_t g_caprun;
static DkResHandle* g_th; static uint32_t g_capth;                       /* 8 texture handles per state */
static uint8_t* g_tgw; static uint32_t g_captgw;                         /* targets written by this batch */
static DkBlendFactor bf(int f, int dst_alpha)
{
    if (!dst_alpha) { if (f == 7) return DkBlendFactor_One; if (f == 8) return DkBlendFactor_Zero; if (f == 11) return DkBlendFactor_Zero; }
    return f >= 1 && f <= 11 ? (DkBlendFactor)f : DkBlendFactor_One;
}
static int state_ck(const RrState* S)      /* does this state draw with a colour key (needs rrc_fsh)? */
{
    if (S->ckey) for (int k = 0; k < S->nst && k < 4; ++k) if (S->st[k].has_ck && S->st[k].nlv > 0) return 1;
    return 0;
}
/* Uniform blocks of the current batch: most draws use one of a few different blocks, and writing 768 bytes to uncached memory per draw was
   5% of the game thread's time on hardware. A state used before in this batch, or a block with the same contents, is not written again. */
#define UC_N 64
static struct { Ubo u; uint32_t off; int used; } g_uc[UC_N];
static uint32_t* g_stubo; static uint32_t g_capstubo;                    /* per state: ring offset + 1, or 0 */
static uint32_t ubo_put(const Ubo* u)
{
    uint32_t ns = u->f0[0] < 0 ? 0 : u->f0[0] > 8 ? 8 : (uint32_t)u->f0[0]; size_t n = offsetof(Ubo, st) + ns * sizeof(UStage);   /* the stages after these are zero; the count is part of the block */
    uint64_t h = 1469598103934665603ull, w; const uint8_t* p = (const uint8_t*)u;
    for (size_t i = 0; i + 8 <= n; i += 8) { memcpy(&w, p + i, 8); h = (h ^ w) * 1099511628211ull; h ^= h >> 32; }
    uint32_t k = (uint32_t)(h ^ (h >> 17)) & (UC_N - 1);
    if (g_uc[k].used && !memcmp(&g_uc[k].u, u, n)) return g_uc[k].off;
    uint32_t off = ring_alloc(UBO_SIZE, DK_UNIFORM_BUF_ALIGNMENT);
    memcpy(data_cpu(off), u, sizeof *u);
    g_uc[k].u = *u; g_uc[k].off = off; g_uc[k].used = 1; rr_deko3d_nubo++;
    return off;
}
/* The fast shader that gives exactly rr_fsh's result for this state (index into g_fshf), or -1. These two cover over 99% of the pixels in captured
   gameplay frames (tests/replay/rr_sigstat.c); rr_fsh compiles to 22 KB of GPU code, these to 0.3 KB, and without discard. */
static int fast_of(const RrState* S)
{
    if (S->nst < 1 || S->nst > 2 || S->spec || (S->fog && S->fogtable) || (S->atest && S->afunc >= 1 && S->afunc <= 7) || state_ck(S)) return -1;
    const RrStage *a = &S->st[0], *b = &S->st[1];
    if (!a->nlv || a->tci || a->colorop != 4 || a->ca1 != 2 || a->ca2 != 0 || a->alphaop != 4 || a->aa1 != 2 || a->aa2 != 0) return -1;
    if (S->nst == 1) return 1;
    return b->nlv && b->tci && b->colorop == 8 && b->ca1 == 2 && b->ca2 == 1 && b->alphaop == 1 ? 2 : -1;
}
static void dk_run(const RrFrame* f)
{

    g_serial++;
    free_orphans();
    if (g_capth < f->nst * 8u) { g_capth = f->nst * 8u + 2048; free(g_th); g_th = (DkResHandle*)malloc(sizeof(DkResHandle) * g_capth); }
    if (g_captgw < f->ntg) { g_captgw = f->ntg + 64; free(g_tgw); g_tgw = (uint8_t*)malloc(g_captgw); }
    memset(g_tgw, 0, f->ntg);
    uint64_t t_start = armGetSystemTick(), w_start = g_t_wait;
    g_repset[g_slot] = 0; dkCmdBufReportCounter(g_cb, DkCounter_Timestamp, dkMemBlockGetGpuAddr(g_rep) + 256u * (uint32_t)g_slot);
    dkCmdBufBarrier(g_cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);   /* after the batch in flight */
    TR("run: targets");
    /* 1. targets and textures to the GPU */
    GTg* gt[64] = { 0 };
    for (uint32_t k = 0; k < f->ntg; ++k) gt[k] = tg_prepare(&f->tg[k]);
    TR("run: textures");
    for (uint32_t s = 0; s < f->nst; ++s) {
        const RrState* S = &f->st[s];
        if (S->nst > 4) { static int warned; if (!warned++) fprintf(stderr, "[deko3d] a state uses %d texture stages; the shader draws 4\n", S->nst); }
        for (int k = 0; k < 8; ++k) {
            DkResHandle h = dkMakeTextureHandle(0, 0);
            if (k >= 4) {                                          /* the colour-key shader's point-sampled copy of stage k - 4 */
                const RrStage* st = &S->st[k - 4];
                if (state_ck(S) && k - 4 < S->nst && st->nlv > 0 && st->has_ck) {
                    RrStage p = *st; p.magf = p.minf = 1;
                    int d = tex_prepare(f, st);
                    if (d >= 0) h = dkMakeTextureHandle((uint32_t)d, (uint32_t)sampler_of(&p, (int)g_texs[g_surf_tex[f->tex[st->lv[0]].surf] - 1].nlv));
                }
            } else
            if (k < S->nst && S->st[k].nlv > 0) {
                int d = tex_prepare(f, &S->st[k]);
                if (d >= 0) h = dkMakeTextureHandle((uint32_t)d, (uint32_t)sampler_of(&S->st[k], (int)g_texs[g_surf_tex[f->tex[S->st[k].lv[0]].surf] - 1].nlv));
            }
            g_th[s * 8u + (uint32_t)k] = h;
        }
    }
    dkCmdBufBarrier(g_cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache | DkInvalidateFlags_Zcull);   /* Zcull: it does not see depth that was uploaded by a copy */
    /* 2. vertices, in item order, grouped into runs of one primitive type and state */
    uint32_t vbytes = (f->nit * 3u + 6u) * (uint32_t)sizeof(RrVtx);
    for (uint32_t i = 0; i < f->nit; ++i) if (f->it[i].kind == RR_CLEAR) vbytes += 3u * (uint32_t)sizeof(RrVtx);   /* a clear is 6 vertices */
    int own = vbytes <= VTX_SIZE;       /* else: the data ring */
    {   uint32_t need = (own ? 0 : vbytes) + (f->nit + 1u) * UBO_SIZE + 4096u;   /* no ring wrap while drawing */
        if (g_ring + need > DATA_SIZE) { rr_deko3d_nwait[1]++; submit_wait(); } }
    uint32_t voff, nv = 0, nrun = 0;
    if (own) { if (g_vpos[g_slot] + vbytes > VTX_SIZE) g_vpos[g_slot] = 0; voff = (uint32_t)g_slot * VTX_SIZE + g_vpos[g_slot]; }
    else voff = ring_alloc(vbytes, 256);
    DkMemBlock vmem = own ? g_vtx : g_data;
    RrVtx* vb = (RrVtx*)((uint8_t*)dkMemBlockGetCpuAddr(vmem) + voff);
    if (g_caprun < f->nit + 1) { g_caprun = f->nit + 1024; free(g_runs); g_runs = (Run*)malloc(sizeof(Run) * g_caprun); }
    for (uint32_t i = 0; i < f->nit; ++i) {
        const RrItem* it = &f->it[i];
        if (it->kind == RR_CLEAR) {
            const RrClear* c = &it->cl;
            float x0 = (float)c->x0 - 0.5f, y0 = (float)c->y0 - 0.5f, x1 = (float)c->x1 - 0.5f, y1 = (float)c->y1 - 0.5f;
            float q[6][2] = { { x0, y0 }, { x1, y0 }, { x0, y1 }, { x1, y0 }, { x1, y1 }, { x0, y1 } };
            for (int k = 0; k < 6; ++k) { memset(&vb[nv + (uint32_t)k], 0, sizeof(RrVtx)); vb[nv + (uint32_t)k].x = q[k][0]; vb[nv + (uint32_t)k].y = q[k][1]; vb[nv + (uint32_t)k].z = c->z; vb[nv + (uint32_t)k].w = 1.f; }
            g_runs[nrun++] = (Run){ DkPrimitive_Triangles, -1, (int)i, nv, 6 }; nv += 6;
            if (c->target >= 0 && (c->flags & 1u)) g_tgw[c->target] = 1;
            if (c->zbuf >= 0 && (c->flags & 2u)) g_tgw[c->zbuf] = 1;
            continue;
        }
        const RrState* S = &f->st[it->state];
        int prim = it->kind == RR_TRI ? DkPrimitive_Triangles : DkPrimitive_Lines, n = it->kind == RR_TRI ? 3 : 2;
        if (it->kind == RR_TRI) {             /* rt_swr.c's degenerate and cull tests */
            const RrVtx *a = &it->v[0], *b = &it->v[1], *c = &it->v[2];
            float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
            if (!(area > 1e-12f || area < -1e-12f)) continue;
            if ((S->cull == 2 && area > 0) || (S->cull == 3 && area < 0)) continue;
        }
        if (nrun && g_runs[nrun - 1].state == it->state && g_runs[nrun - 1].prim == prim) g_runs[nrun - 1].count += (uint32_t)n;
        else g_runs[nrun++] = (Run){ prim, it->state, -1, nv, (uint32_t)n };
        memcpy(&vb[nv], it->v, sizeof(RrVtx) * (size_t)n); nv += (uint32_t)n;
        g_tgw[S->target] = 1; if (S->zbuf >= 0 && S->zwrite) g_tgw[S->zbuf] = 1;
    }
    if (own) g_vpos[g_slot] += nv * (uint32_t)sizeof(RrVtx);
    TR("run: commands");
    /* 3. commands */
    static const DkVtxAttribState attr[4] = {
        { .bufferId = 0, .offset = 0, .size = DkVtxAttribSize_4x32, .type = DkVtxAttribType_Float },
        { .bufferId = 0, .offset = 16, .size = DkVtxAttribSize_4x32, .type = DkVtxAttribType_Float },
        { .bufferId = 0, .offset = 32, .size = DkVtxAttribSize_4x32, .type = DkVtxAttribType_Float },
        { .bufferId = 0, .offset = 48, .size = DkVtxAttribSize_4x32, .type = DkVtxAttribType_Float } };
    static const DkVtxBufferState vbs = { sizeof(RrVtx), 0 };
    DkShader const* sh[2] = { &g_vsh, &g_fsh };
    dkCmdBufBindShaders(g_cb, DkStageFlag_GraphicsMask, sh, 2);
    dkCmdBufBindImageDescriptorSet(g_cb, dkMemBlockGetGpuAddr(g_desc), DESC_IMAGES);
    dkCmdBufBindSamplerDescriptorSet(g_cb, dkMemBlockGetGpuAddr(g_desc) + 32u * DESC_IMAGES, DESC_SAMPLERS);
    dkCmdBufBindVtxAttribState(g_cb, attr, 4);
    dkCmdBufBindVtxBufferState(g_cb, &vbs, 1);
    DkRasterizerState rs; dkRasterizerStateDefaults(&rs); rs.cullMode = DkFace_None; rs.depthClampEnable = 1;
    dkCmdBufBindRasterizerState(g_cb, &rs);
    dkCmdBufSetLineWidth(g_cb, 1.f);
    int cur_t = -2, cur_z = -2; DkShader const* cur_fs = &g_fsh; uint32_t cur_u = 0xFFFFFFFFu;
    for (int k = 0; k < UC_N; ++k) g_uc[k].used = 0;                    /* the ring moves on with every batch */
    if (g_capstubo < f->nst) { g_capstubo = f->nst + 1024; free(g_stubo); g_stubo = (uint32_t*)malloc(sizeof(uint32_t) * g_capstubo); }
    memset(g_stubo, 0, sizeof(uint32_t) * f->nst);
    rr_deko3d_nrun += nrun;
    if (rr_deko3d_maxruns >= 0 && nrun > (uint32_t)rr_deko3d_maxruns) nrun = (uint32_t)rr_deko3d_maxruns;
    for (uint32_t r = 0; r < nrun; ++r) {
        const Run* R = &g_runs[r];
        Ubo u; int t, z, blend = 0, zt = 0, zw = 0, zf = 8, sb = 2, db = 1, mask = DkColorMask_RGBA;
        DkScissor sc;
        if (R->clear >= 0) {
            const RrClear* c = &f->it[R->clear].cl;
            t = c->target; z = c->zbuf;
            memset(&u, 0, sizeof u); u.f1[3] = 1; unp4(c->argb, u.clr);
            if (!(c->flags & 1u)) mask = 0;
            if ((c->flags & 2u) && z >= 0) { zt = 1; zw = 1; zf = 8; }
            const RrTarget* tt = t >= 0 ? &f->tg[t] : &f->tg[z];
            u.view[2] = 1.f / (float)tt->w; u.view[3] = 1.f / (float)tt->h;
            sc = (DkScissor){ 0, 0, tt->w, tt->h };
        } else {
            const RrState* S = &f->st[R->state];
            t = S->target; z = S->zbuf;
            if (!g_stubo[R->state]) ubo_from_state(&u, S, f->tg[t].w, f->tg[t].h);
            blend = S->blend; sb = S->sb; db = S->db;
            if (sb == 12) { sb = 5; db = 6; } else if (sb == 13) { sb = 6; db = 5; }
            if (z >= 0) { zt = 1; zw = S->zwrite; zf = S->zfunc ? S->zfunc : 8; }
            int x0 = S->cx0 > 0 ? S->cx0 : 0, y0 = S->cy0 > 0 ? S->cy0 : 0;
            int x1 = S->cx1 < (int)f->tg[t].w ? S->cx1 : (int)f->tg[t].w, y1 = S->cy1 < (int)f->tg[t].h ? S->cy1 : (int)f->tg[t].h;
            if (x1 <= x0 || y1 <= y0) continue;
            sc = (DkScissor){ (uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) };
        }
        if ((t >= 0 && !gt[t]) || (z >= 0 && !gt[z])) continue;
        if (t != cur_t || z != cur_z) {
            DkImageView cv, zv; DkImageView const* cvp[1];
            if (t >= 0) { dkImageViewDefaults(&cv, &gt[t]->img); cvp[0] = &cv; }
            if (z >= 0) dkImageViewDefaults(&zv, &gt[z]->img);
            dkCmdBufBindRenderTargets(g_cb, cvp, t >= 0 ? 1 : 0, z >= 0 ? &zv : NULL);
            const RrTarget* tt = t >= 0 ? &f->tg[t] : &f->tg[z];
            DkViewport vp = { 0.f, 0.f, (float)tt->w, (float)tt->h, 0.f, 1.f };
            dkCmdBufSetViewports(g_cb, 0, &vp, 1);
            cur_t = t; cur_z = z;
        }
        int dalpha = t >= 0 && f->tg[t].mask[3] != 0;
        if (t >= 0 && !dalpha) mask &= DkColorMask_RGB;                 /* X8 targets keep alpha 0xFF */
        uint32_t uoff;
        if (R->clear < 0 && g_stubo[R->state]) uoff = g_stubo[R->state] - 1u;
        else { uoff = ubo_put(&u); if (R->clear < 0) g_stubo[R->state] = uoff + 1u; }
        if (uoff != cur_u) {
            DkBufExtents ub = { data_gpu(uoff), UBO_SIZE };
            dkCmdBufBindUniformBuffers(g_cb, DkStage_Vertex, 0, &ub, 1);
            dkCmdBufBindUniformBuffers(g_cb, DkStage_Fragment, 0, &ub, 1);
            cur_u = uoff;
        }
        DkShader const* fs = &g_fsh; int fi = !rr_deko3d_fast ? -1 : R->clear >= 0 ? 0 : fast_of(&f->st[R->state]);
        if (fi >= 0) fs = &g_fshf[fi]; else if (R->clear < 0 && state_ck(&f->st[R->state])) fs = &g_fshck;
        if (fs != cur_fs) { dkCmdBufBindShaders(g_cb, DkStageFlag_Fragment, &fs, 1); cur_fs = fs; }
        if (R->clear < 0) dkCmdBufBindTextures(g_cb, DkStage_Fragment, 0, &g_th[(uint32_t)R->state * 8u], 8);
        dkCmdBufSetScissors(g_cb, 0, &sc, 1);
        DkDepthStencilState ds; dkDepthStencilStateDefaults(&ds);
        ds.depthTestEnable = (uint32_t)zt; ds.depthWriteEnable = (uint32_t)zw; ds.depthCompareOp = (DkCompareOp)zf;
        dkCmdBufBindDepthStencilState(g_cb, &ds);
        DkColorState cs; dkColorStateDefaults(&cs); dkColorStateSetBlendEnable(&cs, 0, blend != 0);
        dkCmdBufBindColorState(g_cb, &cs);
        if (blend) {
            DkBlendState bs; dkBlendStateDefaults(&bs);
            dkBlendStateSetFactors(&bs, bf(sb, dalpha), bf(db, dalpha), sb == 11 ? DkBlendFactor_One : bf(sb, dalpha), db == 11 ? DkBlendFactor_One : bf(db, dalpha));
            dkCmdBufBindBlendStates(g_cb, 0, &bs, 1);
        }
        DkColorWriteState cw; dkColorWriteStateDefaults(&cw); dkColorWriteStateSetMask(&cw, 0, (uint32_t)mask);
        dkCmdBufBindColorWriteState(g_cb, &cw);
        DkBufExtents vbx = { dkMemBlockGetGpuAddr(vmem) + voff, nv * (uint32_t)sizeof(RrVtx) };
        dkCmdBufBindVtxBuffers(g_cb, 0, &vbx, 1);
        if (rr_deko3d_dbg & 1) dkCmdBufBarrier(g_cb, DkBarrier_Primitives, DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_Descriptors);
        if (rr_deko3d_dbg & 2) dkCmdBufBarrier(g_cb, DkBarrier_Fragments, 0);
        dkCmdBufDraw(g_cb, (DkPrimitive)R->prim, R->count, 1, R->first, 0);
    }
    TR("run: submit");
    dkCmdBufReportCounter(g_cb, DkCounter_Timestamp, dkMemBlockGetGpuAddr(g_rep) + 256u * (uint32_t)g_slot + 16u); g_repset[g_slot] = 1;
    submit_async();
    g_t_run += (armGetSystemTick() - t_start) - (g_t_wait - w_start); g_nflush++;
    TR("run: done");
    for (uint32_t k = 0; k < f->ntg; ++k) if (g_tgw[k] && gt[k]) gt[k]->cpu_valid = 0;
    if (rr_deko3d_log) fprintf(stderr, "[deko3d] flush: %u items, %u runs, %u states, %u targets\n", f->nit, nrun, f->nst, f->ntg);
}
static void dk_sync(int surf)
{
    if (surf <= 0 || surf >= GT_MAX) return;
    GTg* g = &g_tg[surf];
    if (g->have && !g->cpu_valid && (g->px || g->depth)) {
        tg_download(g);
        static int twice = -1; if (twice < 0) twice = getenv("AVP2_READTWICE") != NULL;   /* tests in Eden, see rr_deko3d_again */
        if (twice) { svcSleepThread(50000000ll); tg_download(g); }
    }
}
/* replay app: read the GPU's finished picture once more. In Eden the last part of a read-back sometimes reaches memory after the fence has passed
   (top rows stale, about 1 run in 49): the second read tells that apart from wrong drawing */
void rr_deko3d_again(int surf)
{
    if (surf <= 0 || surf >= GT_MAX || !g_tg[surf].have || !g_tg[surf].gpu_valid) return;
    svcSleepThread(50000000ll); g_tg[surf].cpu_valid = 0; dk_sync(surf);
}
static void dk_wrote(int surf)
{
    if (surf <= 0 || surf >= GT_MAX) return;
    GTg* g = &g_tg[surf];
    if (g->have) { g->gpu_valid = 0; g->cpu_valid = 1; }
}
/* presenting: the platform layer (rt_hostswitch.c) sets rr_deko3d_show to put a rectangle of a GPU image on the screen */
int (*rr_deko3d_show)(const DkImage* img, uint32_t w, uint32_t h, int x0, int y0, int x1, int y1);
static int dk_present(int surf, int x0, int y0, int x1, int y1)
{
    if (!rr_deko3d_show || surf <= 0 || surf >= GT_MAX) return 0;
    GTg* g = &g_tg[surf];
    if (!g->have || g->isz || !g->gpu_valid) return 0;    /* the CPU copy is newer (2D blits only): the caller shows that */
    return rr_deko3d_show(&g->img, g->w, g->h, x0, y0, x1, y1);
}
const RrBackend rr_deko3d = { "deko3d", dk_run, dk_sync, dk_wrote, dk_present };

/* the GPU image of a target (for presenting it), or NULL */
const DkImage* rr_deko3d_image(int surf) { return surf > 0 && surf < GT_MAX && g_tg[surf].have ? &g_tg[surf].img : NULL; }

static int load_shader(DkShader* sh, uint32_t* codeoff, const char* path)
{
    FILE* f = fopen(path, "rb"); if (!f) { fprintf(stderr, "[deko3d] cannot open %s\n", path); return 0; }
    fseek(f, 0, SEEK_END); uint32_t n = (uint32_t)ftell(f); fseek(f, 0, SEEK_SET);
    if (*codeoff + n > CODE_SIZE) { fclose(f); return 0; }
    size_t got = fread((uint8_t*)dkMemBlockGetCpuAddr(g_code) + *codeoff, 1, n, f); fclose(f);
    if (got != n) return 0;
    DkShaderMaker m; dkShaderMakerDefaults(&m, g_code, *codeoff); dkShaderInitialize(sh, &m);
    *codeoff += (n + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
    return 1;
}
void rr_deko3d_exit(void)             /* give the GPU memory back (uncached blocks must not outlive the app: the loader reuses the heap) */
{
    dkQueueWaitIdle(g_q); dkCmdBufDestroy(g_cb);
    dkMemBlockDestroy(g_cmdmem); dkMemBlockDestroy(g_data); dkMemBlockDestroy(g_vtx); dkMemBlockDestroy(g_code); dkMemBlockDestroy(g_img); dkMemBlockDestroy(g_desc); dkMemBlockDestroy(g_rep);
}
/* debugging (replay app): draw with another fragment shader from now on (each file is loaded once) */
int rr_deko3d_use_fsh(const char* shader_dir, const char* name)
{
    static struct { char name[16]; DkShader sh; } c[8]; static int n;
    int i; for (i = 0; i < n && strcmp(c[i].name, name); ++i) {}
    if (i == n) {
        char p[256]; snprintf(p, sizeof p, "%s/%s.dksh", shader_dir, name);
        if (n == 8 || !load_shader(&c[n].sh, &g_codeoff, p)) return 0;
        snprintf(c[n++].name, sizeof c[0].name, "%s", name);
    }
    g_fsh = c[i].sh;
    return 1;
}
int rr_deko3d_init(DkDevice dev, DkQueue q, const char* shader_dir)
{
    g_dev = dev; g_q = q;
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, dev, 2u * CMD_SIZE); m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached; g_cmdmem = dkMemBlockCreate(&m);
    dkMemBlockMakerDefaults(&m, dev, 2u * DATA_SIZE); m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached; g_data = dkMemBlockCreate(&m);
    dkMemBlockMakerDefaults(&m, dev, 2u * VTX_SIZE); m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached; g_vtx = dkMemBlockCreate(&m);
    dkMemBlockMakerDefaults(&m, dev, CODE_SIZE); m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code; g_code = dkMemBlockCreate(&m);
    dkMemBlockMakerDefaults(&m, dev, IMG_SIZE); m.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image; g_img = dkMemBlockCreate(&m);
    dkMemBlockMakerDefaults(&m, dev, (32u * (DESC_IMAGES + DESC_SAMPLERS) + 0xFFFu) & ~0xFFFu); m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached; g_desc = dkMemBlockCreate(&m);
    dkMemBlockMakerDefaults(&m, dev, 4096); m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached; g_rep = dkMemBlockCreate(&m);
    if (!g_rep || !g_cmdmem || !g_data || !g_vtx || !g_code || !g_img || !g_desc) { fprintf(stderr, "[deko3d] out of memory\n"); return 0; }
    memset(dkMemBlockGetCpuAddr(g_desc), 0, 32u * (DESC_IMAGES + DESC_SAMPLERS));
    g_free[0].off = 0; g_free[0].size = IMG_SIZE; g_nfree = 1;
    for (int i = 0; i < DESC_IMAGES; ++i) g_freedesc[i] = DESC_IMAGES - 1 - i;
    g_nfreedesc = DESC_IMAGES - 1;     /* descriptor 0 stays empty: the handle of stages without a texture */
    DkCmdBufMaker cm; dkCmdBufMakerDefaults(&cm, dev); g_cb = dkCmdBufCreate(&cm);
    dkCmdBufAddMemory(g_cb, g_cmdmem, 0, CMD_SIZE);
    /* descriptor 0: a 1x1 white texture, sampler 0: a default sampler. Stages without a texture use handle (0, 0), and
       the GPU (and emulators) may read every bound descriptor, so these must be valid. */
    {   static DkImage white; uint32_t off, size;
        make_image(&white, &off, &size, DkImageFormat_BGRA8_Unorm, 0, 1, 1, 1);
        uint32_t so = ring_alloc(4, 256); *(uint32_t*)data_cpu(so) = 0xFFFFFFFFu;
        DkCopyBuf src = { data_gpu(so), 0, 0 }; DkImageView v; dkImageViewDefaults(&v, &white);
        DkImageRect r = { 0, 0, 0, 1, 1, 1 };
        dkCmdBufCopyBufferToImage(g_cb, &src, &v, &r, 0);
        DkImageDescriptor d; dkImageDescriptorInitialize(&d, &v, false, false);
        memcpy(dkMemBlockGetCpuAddr(g_desc), &d, sizeof d);
        RrStage z; memset(&z, 0, sizeof z); sampler_of(&z, 1);
        submit_wait();
    }
    char p[256];
    snprintf(p, sizeof p, "%s/rr_vsh.dksh", shader_dir); if (!load_shader(&g_vsh, &g_codeoff, p)) return 0;
    snprintf(p, sizeof p, "%s/%s.dksh", shader_dir, rr_deko3d_fsh); if (!load_shader(&g_fsh, &g_codeoff, p)) return 0;
    snprintf(p, sizeof p, "%s/rrc_fsh.dksh", shader_dir); if (!load_shader(&g_fshck, &g_codeoff, p)) return 0;
    for (int i = 0; i < 3; ++i) { snprintf(p, sizeof p, "%s/rrf%d_fsh.dksh", shader_dir, i); if (!load_shader(&g_fshf[i], &g_codeoff, p)) return 0; }
    return 1;
}
