// Shared state of the fake DirectDraw 7 / Direct3D 7 (rt_ddraw.c) and its software rasterizer (rt_raster.c).
// d3d.ren is lifted and runs unchanged; it talks to the graphics card only through these COM objects.
#ifndef RT_DDRAW_H
#define RT_DDRAW_H
#include "rt.h"

/* DDPIXELFORMAT flags */
#define DDPF_ALPHAPIXELS 0x1u
#define DDPF_FOURCC 0x4u
#define DDPF_PALETTEINDEXED8 0x20u
#define DDPF_RGB 0x40u
#define DDPF_ZBUFFER 0x400u

typedef struct {
    uint32_t flags, bits;             /* bits per pixel (z depth for a z buffer) */
    uint32_t fourcc;                  /* DDPF_FOURCC: DXT1..DXT5 (bits 0; the surface holds 4x4 blocks) */
    uint32_t m[4];                    /* masks R, G, B, A (m[0] = z mask for a z buffer) */
    uint8_t sh[4], nb[4];             /* shift and bit count per channel */
} PixFmt;

#define MAX_SURF 16384
typedef struct {
    int used;
    uint32_t obj;                     /* guest COM object (vtable, kind, index) */
    int32_t ref;
    uint32_t w, h, pitch, bpp;        /* bpp = bytes per pixel */
    uint32_t mem;                     /* guest address of the pixels */
    uint32_t caps, caps2;
    PixFmt pf;
    int has_ck; uint32_t ck;          /* source color key (DDCKEY_SRCBLT), raw pixel value */
    int next;                         /* attached back buffer / next mipmap level, -1 none */
    int zbuf;                         /* attached z buffer, -1 none */
    int root;                         /* -1: created by the caller; else the surface whose complex chain made it */
    float* depth;                     /* z buffer contents (host) */
    uint32_t* argb;                   /* decoded ARGB8888 copy for texturing */
    int argb_valid; uint32_t argb_ver;     /* argb_ver: bumped on every decode (texture identity for GPU backends) */
} Surf;
extern Surf g_surf[MAX_SURF];

typedef struct {
    uint32_t rs[256];                 /* render states */
    uint32_t tss[8][32];              /* texture stage states */
    int tex[8];                       /* surface per stage, -1 none */
    int target;                       /* render target surface */
    int32_t vp_x, vp_y, vp_w, vp_h; float vp_minz, vp_maxz;
    float m[4][16];                   /* 1 world, 2 view, 3 projection (index 0 unused) */
} D3DState;
extern D3DState g_d3d;

/* rt_raster.c */
void rr_draw(uint32_t prim, uint32_t fvf, uint32_t verts, uint32_t nverts, uint32_t idx, uint32_t nidx);
void rr_clear(uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, float z);
uint32_t rr_fvf_stride(uint32_t fvf);
uint32_t rr_unpack(const PixFmt* pf, uint32_t pix);     /* raw pixel -> ARGB8888 */
uint32_t rr_pack(const PixFmt* pf, uint32_t argb);      /* ARGB8888 -> raw pixel */
uint32_t rr_key_mask(const Surf* s);
uint32_t rr_dxt_size(uint32_t fourcc, uint32_t w, uint32_t h);   /* bytes of a DXT image, 0 = not a DXT format */
uint32_t rr_load_pixel(const Surf* s, uint32_t x, uint32_t y);
void rr_store_pixel(const Surf* s, uint32_t x, uint32_t y, uint32_t raw);
const uint32_t* rr_texture(int s);                     /* decoded ARGB of surface s (rebuilt when stale) */
void rr_flush(void); void rr_finish(void);                                   /* run recorded draws (before surface memory is read or written) */
void rr_flush_surf(int i);                              /* run them if any writes surface i */
int rr_colorfill(int i, int x0, int y0, int x1, int y1, uint32_t raw);   /* DDBLT_COLORFILL of a 3D target as a recorded clear (0: not one) */
int rr_pending(int i);                                  /* recorded draws that write surface i are waiting for the flush */
int rr_on_gpu(int i);                                   /* the newest picture of surface i is on the GPU, or recorded */
void rr_overlay(int i, int x0, int y0, int w, int h, uint32_t* argb);   /* record: copy the texels with alpha 255 onto target i (takes argb) */
void rr_surf_written(int i);                            /* the CPU changed surface i (GPU backends re-upload) */
int rr_present(int i, int x0, int y0, int x1, int y1); /* flush; 1 if the backend showed surface i itself */
extern uint32_t rr_nflush;
int g_nthreads_dbg(void);
extern double rr_flush_time, rr_busy_sum, rr_busy_max;   /* seconds: flushing, worker busy time (sum, and slowest worker per flush) */
extern uint32_t rr_stat_tris, rr_stat_pixels;
extern uint32_t rr_stat_tested, rr_frame;
extern double rr_time; double rr_now(void);
extern double rr_dec_time, rr_dec_px; extern uint32_t rr_dec_n;   /* texture decodes (time, texels, count) */

/* rt_render.c: one finished frame (window, AVP2_SHOT, AVP2_FRAMES, scripted keys) */
void rt_render_frame(const uint32_t* argb, uint32_t w, uint32_t h, uint32_t pitch);
#endif
