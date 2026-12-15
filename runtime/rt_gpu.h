// The recorded frame: what rt_raster.c (the Direct3D 7 front end) hands to a drawing backend at rr_flush.
// Backends: rt_swr.c (software rasterizer, PC) and switch/rt_deko3d.c (deko3d, Nintendo Switch). A backend sees only this
// structure: Direct3D 7 state values per draw, screen-space vertices (already transformed, clipped and projected) and
// decoded ARGB8888 textures. Items must be drawn in order. Nothing here points into guest memory except RrTarget.px.
#ifndef RT_GPU_H
#define RT_GPU_H
#include <stdint.h>

/* vertex attributes: a[0..3] diffuse r g b a, a[4..7] specular r g b + vertex fog factor, a[8..9] stage 0 u v,
   a[10..11] stage 1 u v (0..1 floats). x y: pixels, centres at integers (Direct3D 7); z: 0..1 depth; w: rhw (1/w). */
#define RR_NA 12
typedef struct { float x, y, z, w; float a[RR_NA]; } RrVtx;   /* w holds rhw */

/* a surface drawn into (render target or z buffer). px/depth are the CPU copies the software backend writes;
   a GPU backend keeps its own image per surf and writes back to px only when asked (RrBackend.sync_to_cpu). */
typedef struct {
    int surf;                         /* rt_ddraw.c surface index (identity across frames) */
    uint32_t w, h, pitch, bpp;        /* bpp: bytes per pixel */
    uint32_t mask[4];                 /* R G B A masks of the pixel format */
    uint8_t* px;                      /* pixels (host address), NULL for a z buffer */
    float* depth;                     /* z values (host), NULL for a colour target */
} RrTarget;

/* one mip level of a texture, decoded. (surf, ver) names its contents: ver changes whenever the surface's pixels do. */
typedef struct { int surf; uint32_t ver, w, h; const uint32_t* argb; } RrTex;

typedef struct {
    uint8_t colorop, ca1, ca2, alphaop, aa1, aa2;     /* D3DTOP_*, D3DTA_* (with D3DTA_COMPLEMENT 0x10, ALPHAREPLICATE 0x20) */
    uint8_t tci;                                      /* coordinate set: 0 = a[8..9], 1 = a[10..11] */
    uint8_t addru, addrv, magf, minf, mipf;           /* D3DTADDRESS_*, D3DTFG_* / D3DTFN_* / D3DTFP_* */
    uint8_t nlv, has_ck;                              /* mip levels (0: no texture), colour-keyed texels have ARGB 0 */
    float lodbias;
    int32_t lv[16];                                   /* RrFrame.tex index per mip level */
} RrStage;

typedef struct {
    int16_t target, zbuf;             /* RrFrame.tg indices; zbuf -1: no z buffer bound or ZENABLE off */
    int32_t cx0, cy0, cx1, cy1;       /* clip rectangle (the viewport), x1/y1 exclusive */
    uint8_t zfunc, zwrite;            /* D3DCMP_*, ZWRITEENABLE */
    uint8_t blend, sb, db;            /* ALPHABLENDENABLE, D3DBLEND_* source / destination */
    uint8_t atest, aref, afunc;       /* ALPHATESTENABLE, reference 0..255, D3DCMP_* */
    uint8_t ckey, spec, cull;         /* COLORKEYENABLE, SPECULARENABLE, D3DCULL_* */
    uint8_t fog, fogtable, nst;       /* FOGENABLE, D3DFOG_* table mode (0: vertex fog in a[7]), stages in use */
    uint32_t fogcolor, tfactor;       /* ARGB */
    float zbias;                      /* subtracted from z */
    float fstart, fend, fdens;        /* table fog, in w */
    RrStage st[8];
} RrState;

enum { RR_TRI, RR_LINE, RR_CLEAR };
typedef struct {
    int16_t target, zbuf;             /* RrFrame.tg indices (-1 none) */
    int32_t x0, y0, x1, y1;           /* rectangle, x1/y1 exclusive, already clipped to the target */
    uint32_t flags;                   /* D3DCLEAR_TARGET 1, D3DCLEAR_ZBUFFER 2 */
    uint32_t raw, argb;               /* colour as a raw pixel of the target's format, and as ARGB */
    float z;
} RrClear;
typedef struct { int32_t kind, state; union { RrVtx v[3]; RrClear cl; }; } RrItem;

typedef struct {
    const RrTarget* tg; uint32_t ntg;
    const RrTex* tex; uint32_t ntex;
    const RrState* st; uint32_t nst;
    const RrItem* it; uint32_t nit;
} RrFrame;

typedef struct {
    const char* name;
    void (*run)(const RrFrame* f);    /* draw every item, in order */
    void (*sync_to_cpu)(int surf);    /* the CPU is about to read or write surface surf: RrTarget.px must hold its pixels */
    void (*cpu_wrote)(int surf);      /* the CPU changed surface surf's pixels (a GPU backend re-uploads before its next use) */
    int (*present)(int surf, int x0, int y0, int x1, int y1);   /* show surf itself (1), or 0: rt_ddraw.c reads px and presents */
    void (*finish)(void);             /* NULL: run() has finished with the frame when it returns. Else it may go on reading the frame (and its texels)
                                         until the next run() or finish() returns (switch/rt_gputhread.c) */
} RrBackend;

extern const RrBackend rr_swr;        /* rt_swr.c */
extern const RrBackend* rr_backend;   /* the active one (rt_raster.c) */

/* rt_rrdump.c: AVP2_DUMPFRAME=N writes every flush of frame N to rrdump_N_K.rrd (frame + target pixels before and after). */
typedef struct {
    RrFrame f;
    uint32_t* before[64]; uint32_t* after[64];   /* per target, w*h: ARGB (colour) or float bits (z), before and after the batch */
    void* blob;                                  /* owns everything */
} RrDump;
void rr_dump_write(const char* path, const RrFrame* f, uint32_t* const* before, uint32_t* const* after);
int rr_dump_read(const char* path, RrDump* d);  /* 0 on success; RrTarget.px/depth point to fresh buffers */
void rr_dump_free(RrDump* d);
#endif
