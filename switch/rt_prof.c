// Sampling profiler for the Switch build (AVP2_PROF=1 in sdmc:/avp2/switch_args.txt; AVP2_PROF_AFTER=N starts at frame N).
//
// A sampler thread wakes every AVP2_PROF_US microseconds (default 1000), pauses the host thread of the guest thread
// that holds the baton (rt_thread.c: exactly one runs), reads its registers (svcSetThreadActivity +
// svcGetThreadContext3, allowed for threads of our own process) and resumes it. It counts the program counter and the
// link register, as offsets from the start of the program (= addresses in build_O2/avp2.elf, linked at 0).
// Every 10 s (and at exit) the counts go to sdmc:/avp2/prof.txt:
//   samples <n> idle <n> interval_us <n>
//   pc <hex offset> <count>        (where the thread was: the hot code itself)
//   lr <hex offset> <count>        (its return address: who called the hot leaf, for leaf functions)
// tests/prof/prof_report.sh turns that into a table of functions (lifted f_XXXXXXXX = guest functions, rt_* = runtime).
#include "rt_game.h"
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t rt_thread_current_id(void);
uint32_t rt_render_frames(void);
extern char _start[];                    /* libnx crt0 entry, at link address 0: where the program was loaded */

#define MAXTH 64
static Handle g_th[MAXTH];
void rt_prof_register(int index)          /* called on each host thread that runs guest code (index: guest thread) */
{
    if (index >= 0 && index < MAXTH) g_th[index] = threadGetCurHandle();
}

#define HBITS 17
#define HSIZE (1u << HBITS)
typedef struct { uint32_t off, n; } Ent;
static Ent g_pc[HSIZE], g_lr[HSIZE];
static uint64_t g_samples, g_idle, g_lost;
static uint32_t g_us = 1000, g_after;   /* AVP2_PROF_AFTER=N: count only from frame N (skip loading) */
static Mutex g_mx;
static volatile int g_stop;
static Thread g_sampler;

static void count(Ent* h, uint64_t a)
{
    uint64_t base = (uint64_t)(uintptr_t)_start;
    if (a < base || a - base >= 0xFFFFFFFFu) return;
    uint32_t off = (uint32_t)(a - base), i = (off * 2654435761u) >> (32 - HBITS);
    for (uint32_t k = 0; k < HSIZE; ++k, i = (i + 1) & (HSIZE - 1)) {
        if (h[i].off == off && h[i].n) { h[i].n++; return; }
        if (!h[i].n) { h[i].off = off; h[i].n = 1; return; }
    }
    g_lost++;
}
static void dump(void)
{
    mutexLock(&g_mx);
    FILE* f = fopen(GAME_DIR "/prof.tmp", "w");
    if (f) {
        fprintf(f, "samples %llu idle %llu interval_us %u lost %llu\n", (unsigned long long)g_samples, (unsigned long long)g_idle, g_us, (unsigned long long)g_lost);
        for (uint32_t i = 0; i < HSIZE; ++i) if (g_pc[i].n) fprintf(f, "pc %x %u\n", g_pc[i].off, g_pc[i].n);
        for (uint32_t i = 0; i < HSIZE; ++i) if (g_lr[i].n) fprintf(f, "lr %x %u\n", g_lr[i].off, g_lr[i].n);
        fclose(f); remove(GAME_DIR "/prof.txt"); rename(GAME_DIR "/prof.tmp", GAME_DIR "/prof.txt");   /* prof.txt is always a whole file */
    }
    mutexUnlock(&g_mx);
}
static void sampler(void* arg)
{
    (void)arg;
    u64 last = armGetSystemTick();
    while (!g_stop) {
        svcSleepThread((s64)g_us * 1000);
        if (rt_render_frames() < g_after) continue;
        uint32_t id = rt_thread_current_id();
        Handle h = id >= 1 && id <= MAXTH ? g_th[id - 1] : 0;
        if (!h) { g_idle++; continue; }
        if (R_FAILED(svcSetThreadActivity(h, ThreadActivity_Paused))) { g_idle++; continue; }
        ThreadContext ctx; Result r = svcGetThreadContext3(&ctx, h);
        svcSetThreadActivity(h, ThreadActivity_Runnable);
        if (R_FAILED(r)) { g_idle++; continue; }
        mutexLock(&g_mx);
        g_samples++;
        count(g_pc, ctx.pc.x);
        count(g_lr, ctx.lr);
        mutexUnlock(&g_mx);
        if (armTicksToNs(armGetSystemTick() - last) > 10000000000ull) { dump(); last = armGetSystemTick(); }
    }
}
/* Long frames: always on (AVP2_HITCH=0 turns it off). When a frame has run for more than 60 ms the game thread's call stack is taken every 5 ms;
   rt_prof_frame (once per frame, from the platform layer) logs a few of them when the frame ends. "[hitch] at N ms: pc ret ret ..." are offsets
   into avp2.elf: tests/prof/hitch.sh names them. */
#define HMAX 400
#define HDEPTH 24
static struct { uint32_t ms; uint32_t n, off[HDEPTH]; } g_hs[HMAX];
static volatile uint32_t g_hn; static volatile u64 g_hframe; static Mutex g_hmx; static Thread g_hthread;
static void hitcher(void* arg)
{
    (void)arg; uint64_t base = (uint64_t)(uintptr_t)_start;
    while (!g_stop) {
        svcSleepThread(5000000);
        u64 fr = g_hframe, now = armGetSystemTick();
        if (!fr || now < fr || armTicksToNs(now - fr) < 60000000ull || g_hn >= HMAX) continue;
        uint32_t id = rt_thread_current_id();
        Handle h = id >= 1 && id <= MAXTH ? g_th[id - 1] : 0;
        if (!h) continue;
        mutexLock(&g_hmx);
        if (g_hframe == fr && R_SUCCEEDED(svcSetThreadActivity(h, ThreadActivity_Paused))) {      /* (nothing that can lock or allocate until it runs again) */
            ThreadContext c; MemoryInfo mi; u32 pi;
            if (R_SUCCEEDED(svcGetThreadContext3(&c, h))) {
                uint32_t n = 0, i = g_hn; uint32_t* o = g_hs[i].off;
                o[n++] = (uint32_t)(c.pc.x - base); o[n++] = (uint32_t)(c.lr - base);
                if (R_SUCCEEDED(svcQueryMemory(&mi, &pi, c.fp)) && (mi.perm & Perm_R)) {
                    u64 fp = c.fp, end = mi.addr + mi.size;
                    while (n < HDEPTH && !(fp & 7u) && fp >= mi.addr && fp + 16 <= end) {
                        u64 next = ((u64*)fp)[0], ret = ((u64*)fp)[1];
                        o[n++] = (uint32_t)(ret - base);
                        if (next <= fp) break;
                        fp = next;
                    }
                }
                g_hs[i].n = n; g_hs[i].ms = (uint32_t)(armTicksToNs(now - fr) / 1000000ull); g_hn = i + 1;
            }
            svcSetThreadActivity(h, ThreadActivity_Runnable);
        }
        mutexUnlock(&g_hmx);
    }
}
void rt_prof_frame(void)
{
    if (!g_hthread.handle) return;
    mutexLock(&g_hmx);
    uint32_t n = g_hn; static uint32_t logged;
    if (n && rt_render_frames() > 100 && logged < 60) {          /* (start-up is long by nature) */
        uint32_t step = n > 8 ? n / 8 : 1; logged++;
        for (uint32_t i = 0; i < n; i += step) {
            char l[HDEPTH * 9 + 8]; size_t w = 0;
            for (uint32_t k = 0; k < g_hs[i].n; ++k) w += (size_t)snprintf(l + w, sizeof l - w, " %x", g_hs[i].off[k]);
            fprintf(stderr, "[hitch] at %u ms:%s\n", g_hs[i].ms, l);
        }
    }
    g_hn = 0; g_hframe = armGetSystemTick();
    mutexUnlock(&g_hmx);
}
void rt_prof_start(void)
{
    const char* hi = getenv("AVP2_HITCH"); mutexInit(&g_hmx);
    if (!(hi && *hi == '0') && R_SUCCEEDED(threadCreate(&g_hthread, hitcher, NULL, NULL, 0x8000, 0x21, 2)) && R_FAILED(threadStart(&g_hthread))) g_hthread.handle = 0;
    const char* e = getenv("AVP2_PROF");
    if (!e || !*e || *e == '0') return;
    const char* us = getenv("AVP2_PROF_US");
    if (us && atoi(us) >= 100) g_us = (uint32_t)atoi(us);
    const char* af = getenv("AVP2_PROF_AFTER"); if (af) g_after = (uint32_t)atoi(af);
    mutexInit(&g_mx);
    /* higher priority than the game (0x2C) so it wakes on time; core 2 (the game thread runs on the default core) */
    if (R_FAILED(threadCreate(&g_sampler, sampler, NULL, NULL, 0x10000, 0x20, 2)) || R_FAILED(threadStart(&g_sampler))) {
        fprintf(stderr, "[prof] cannot start the sampler thread\n"); return;
    }
    fprintf(stderr, "[prof] sampling every %u us into sdmc:/avp2/prof.txt (program start %p)\n", g_us, (void*)_start);
}
void rt_prof_stop(void)
{
    g_stop = 1;
    if (g_hthread.handle) { threadWaitForExit(&g_hthread); threadClose(&g_hthread); g_hthread.handle = 0; }
    if (!g_sampler.handle) return; threadWaitForExit(&g_sampler); threadClose(&g_sampler);
    dump();
    fprintf(stderr, "[prof] %llu samples written to sdmc:/avp2/prof.txt\n", (unsigned long long)g_samples);
}
