// The GPU thread: rr_async is an RrBackend that runs rt_deko3d.c (drawing a recorded frame, presenting it, waiting for the screen)
// on core 2 while the game thread goes on with the next frame.
//
// At most one frame is under way: run() first waits until the previous frame has been drawn and handed to the screen.
// rt_raster.c keeps two sets of recording buffers (see rr_flush) and frees texels a frame still reads only when that frame is done.
// Everything that looks at or changes the CPU copy of a render target waits for the thread first, so rt_deko3d.c itself
// never runs on two threads at once. AVP2_GPUTHREAD=0: everything on the game thread, as before.
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include "rt_gpu.h"

extern const RrBackend rr_deko3d;
#define SURFS 16384                   /* as GT_MAX in rt_deko3d.c; a larger index just waits */
typedef struct { int kind; RrFrame f; int surf, x0, y0, x1, y1; } Job;   /* kind 1 draw, 2 present */
static Job g_job[4]; static uint32_t g_head, g_tail;                     /* head: next to run, tail: next free */
static Mutex g_mx; static CondVar g_cvwork, g_cvdone; static Thread g_th; static int g_on;
static uint8_t g_drawn[SURFS];        /* the GPU image of this surface is its newest copy (game thread only) */
uint64_t rr_async_wait;               /* ticks the game thread has waited for this thread, ever */

static void worker(void* a)
{
    (void)a;
    for (;;) {
        mutexLock(&g_mx);
        while (g_head == g_tail) condvarWait(&g_cvwork, &g_mx);
        Job* j = &g_job[g_head & 3u];
        mutexUnlock(&g_mx);
        if (j->kind == 1) rr_deko3d.run(&j->f); else rr_deko3d.present(j->surf, j->x0, j->y0, j->x1, j->y1);
        mutexLock(&g_mx); g_head++; condvarWakeAll(&g_cvdone); mutexUnlock(&g_mx);
    }
}
static void as_finish(void)           /* wait until the thread has nothing left to do */
{
    mutexLock(&g_mx);
    if (g_head != g_tail) {
        uint64_t t = armGetSystemTick();
        while (g_head != g_tail) condvarWait(&g_cvdone, &g_mx);
        rr_async_wait += armGetSystemTick() - t;
    }
    mutexUnlock(&g_mx);
}
static void post(const Job* j)
{
    mutexLock(&g_mx); g_job[g_tail & 3u] = *j; g_tail++; condvarWakeOne(&g_cvwork); mutexUnlock(&g_mx);
}
static void as_run(const RrFrame* f)
{
    as_finish();
    for (uint32_t k = 0; k < f->ntg; ++k) if (f->tg[k].surf > 0 && f->tg[k].surf < SURFS) g_drawn[f->tg[k].surf] = 1;
    Job j = { .kind = 1, .f = *f };
    post(&j);
}
static void as_sync(int surf) { as_finish(); rr_deko3d.sync_to_cpu(surf); }
static void as_wrote(int surf) { as_finish(); if (surf > 0 && surf < SURFS) g_drawn[surf] = 0; rr_deko3d.cpu_wrote(surf); }
static int as_present(int surf, int x0, int y0, int x1, int y1)
{
    if (surf <= 0 || surf >= SURFS || !g_drawn[surf]) { as_finish(); return rr_deko3d.present(surf, x0, y0, x1, y1); }   /* may say no */
    Job j = { .kind = 2, .surf = surf, .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1 };
    post(&j);                         /* at most one draw and this one are queued: run() waits for both */
    return 1;
}
static const RrBackend rr_async = { "deko3d on its own thread", as_run, as_sync, as_wrote, as_present, as_finish };

void rr_async_finish(void) { if (g_on) as_finish(); }
const RrBackend* rr_async_start(void) /* the backend to use: rr_async, or rr_deko3d when it is off or cannot start */
{
    const char* e = getenv("AVP2_GPUTHREAD");
    if (e && *e == '0') { fprintf(stderr, "[switch] gpu thread off\n"); return &rr_deko3d; }
    mutexInit(&g_mx); condvarInit(&g_cvwork); condvarInit(&g_cvdone);
    /* a little above the log writer (0x2C) on the same core, below the profiler and the hitch recorder (0x20, 0x21) */
    if (R_FAILED(threadCreate(&g_th, worker, NULL, NULL, 0x40000, 0x2B, 2))) { fprintf(stderr, "[switch] cannot create the gpu thread\n"); return &rr_deko3d; }
    if (R_FAILED(threadStart(&g_th))) { threadClose(&g_th); fprintf(stderr, "[switch] cannot start the gpu thread\n"); return &rr_deko3d; }
    g_on = 1; atexit(rr_async_finish);   /* not in the middle of a present while the process goes away */
    fprintf(stderr, "[switch] gpu thread on\n");
    return &rr_async;
}
