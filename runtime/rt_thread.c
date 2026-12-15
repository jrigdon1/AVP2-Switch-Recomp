// Guest threads, events, waits, Sleep and critical sections: cooperative scheduling.
// Every guest thread has its own CPU state, guest stack and TIB (so TLS slots and fs: data are per thread) and runs on
// its own host thread (which holds its C stack: lifted code recurses on the host stack). Only one runs at a time: the
// running thread hands the baton to another only where Windows code may block anyway - a wait that is not satisfied,
// Sleep, a held critical section, thread exit - and once per frame (rt_thread_yield from PeekMessageA). So guest code
// never runs concurrently, and the lifted code and the runtime need no locking.
#include "rt.h"
#include <setjmp.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HANDLE HSem;
static HSem sem_new(void) { return CreateEventA(NULL, FALSE, FALSE, NULL); }   /* auto-reset: one wake per post */
static void sem_up(HSem s) { SetEvent(s); }
static void sem_down(HSem s) { WaitForSingleObject(s, INFINITE); }
static void host_sleep(uint32_t ms) { Sleep(ms); }
static void host_thread_main(void* p);
static DWORD WINAPI win_tramp(LPVOID p) { host_thread_main(p); return 0; }
static int host_thread(void* arg) { HANDLE h = CreateThread(NULL, 16u << 20, win_tramp, arg, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL); if (h) CloseHandle(h); return h != NULL; }
#else
#include <pthread.h>
#include <semaphore.h>
#include <unistd.h>
#include <stdlib.h>
typedef sem_t* HSem;
static HSem sem_new(void) { sem_t* s = malloc(sizeof *s); sem_init(s, 0, 0); return s; }
static void sem_up(HSem s) { sem_post(s); }
static void sem_down(HSem s) { while (sem_wait(s) != 0) {} }
static void host_sleep(uint32_t ms) { usleep(ms * 1000u); }
static void host_thread_main(void* p);
static void* px_tramp(void* p) { host_thread_main(p); return NULL; }
static int host_thread(void* arg)
{
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 16u << 20);
    int ok = pthread_create(&t, &a, px_tramp, arg) == 0; pthread_attr_destroy(&a); if (ok) pthread_detach(t); return ok;
}
#endif

#define IMP(name) static uint32_t imp_##name(CPU* c)
#define UNUSED (void)c
#define INFINITE_MS 0xffffffffu
#define WAIT_TIMEOUT_ 0x102u

/* ---------------- events ---------------- */
typedef struct { int used, manual, signaled; } Event;
#define NEV 256
static Event g_ev[NEV];
#define EV_BASE 0x400u
static Event* ev_get(uint32_t h) { return (h >= EV_BASE && h < EV_BASE + NEV && g_ev[h - EV_BASE].used) ? &g_ev[h - EV_BASE] : NULL; }

/* ---------------- threads ---------------- */
enum { T_FREE, T_READY, T_BLOCKED, T_SUSPENDED, T_DONE };
typedef struct {
    int state; HSem go; CPU* cpu; CPU own;
    uint32_t start, param, exit_code, tib;
    uint32_t wn, wh[64], wall, wcs; uint64_t deadline;   /* what a blocked thread waits for (deadline 0 = none) */
    jmp_buf exit_jb;
    int closed; uint32_t stack, ssz, gen, ended;          /* handle closed: once done, the slot, its host thread and its stacks are used again */
} GThr;
#define MAXT 64
#define TH_BASE 0x01000000u                                /* thread handles: TH_BASE + index + MAXT * use of that slot; index 0 = main thread */
#define TH_END  0x01100000u
static GThr g_t[MAXT];
static int g_cur, g_alive; static uint32_t g_ended;
void (*rt_thread_on_start)(int index);                  /* called on a guest thread's host thread when it first runs */
static GThr* th_get(uint32_t h)                           /* NULL for a handle of an earlier use of the slot: waits treat that as finished */
{
    if (h < TH_BASE || h >= TH_END) return NULL;
    GThr* t = &g_t[(h - TH_BASE) % MAXT]; return t->state != T_FREE && t->gen == (h - TH_BASE) / MAXT ? t : NULL;
}
void rt_thread_close(uint32_t h)                          /* CloseHandle on an event or a thread */
{
    Event* e = ev_get(h); if (e) { e->used = 0; return; }
    GThr* t = th_get(h); if (t) t->closed = 1;
}
static void ensure_main(CPU* c)
{
    if (g_t[0].state != T_FREE) return;
    g_t[0].state = T_READY; g_t[0].cpu = c; g_t[0].tib = c->fs_base ? c->fs_base : RT_TIB; g_t[0].go = sem_new(); g_alive = 1;
}
uint32_t rt_thread_current_id(void) { return (uint32_t)g_cur + 1u; }
void rt_thread_tls_clear(uint32_t slot)                   /* TlsAlloc: a new slot reads 0 in every thread */
{
    if (g_t[0].state == T_FREE) { ST32(RT_TIB + 0xE10u + 4u * slot, 0); return; }
    for (int i = 0; i < MAXT; ++i) if (g_t[i].state != T_FREE && g_t[i].state != T_DONE) ST32(g_t[i].tib + 0xE10u + 4u * slot, 0);
}

static int obj_signaled(uint32_t h)
{
    Event* e = ev_get(h); if (e) return e->signaled;
    GThr* t = th_get(h); if (t) return t->state == T_DONE;
    return 1;                                              /* unknown handles never block */
}
static int can_run(const GThr* t, uint64_t now)
{
    if (t->state == T_READY) return 1;
    if (t->state != T_BLOCKED) return 0;
    if (t->deadline && now >= t->deadline) return 1;
    if (t->wcs) return LD32(t->wcs + 12) == 0;             /* critical section released */
    if (!t->wn) return 0;                                  /* Sleep */
    for (uint32_t i = 0; i < t->wn; ++i) {
        int s = obj_signaled(t->wh[i]);
        if (t->wall && !s) return 0;
        if (!t->wall && s) return 1;
    }
    return t->wall != 0;
}
static const char* st_name(int s) { static const char* n[] = { "free", "ready", "blocked", "suspended", "done" }; return n[s]; }
static void deadlock(void)
{
    fprintf(stderr, "\nguest deadlock: every guest thread waits forever\n");
    for (int i = 0; i < MAXT; ++i) if (g_t[i].state != T_FREE) {
        fprintf(stderr, "  thread %d (start 0x%08x): %s", i + 1, g_t[i].start, st_name(g_t[i].state));
        if (g_t[i].state == T_BLOCKED) {
            if (g_t[i].wcs) fprintf(stderr, " on critical section 0x%08x (owner %u)", g_t[i].wcs, LD32(g_t[i].wcs + 12));
            for (uint32_t k = 0; k < g_t[i].wn; ++k) fprintf(stderr, "%s0x%x", k ? ", " : g_t[i].wall ? " on all of " : " on any of ", g_t[i].wh[k]);
        }
        fprintf(stderr, "\n");
    }
    fflush(stderr); abort();
}
static void switch_to(int i)
{
    if (i == g_cur) return;
    GThr* self = &g_t[g_cur]; int done = self->state == T_DONE;   /* read now: once the other one runs, our slot may be used again */
    g_cur = i;
    sem_up(g_t[i].go);
    if (done) return;                                      /* host_thread_main then waits for the slot's next guest thread */
    sem_down(self->go);                                    /* whoever switches back has set g_cur to us */
}
/* The current thread has set its own state (blocked, done or ready for a yield): run the next thread that can run, in
   round-robin order, ending with the current one; if none can, sleep on the host until the earliest deadline. */
static void reschedule(void)
{
    for (;;) {
        uint64_t now = rt_now_us(), soon = UINT64_MAX;
        for (int k = 1; k <= MAXT; ++k) {
            int i = (g_cur + k) % MAXT; GThr* t = &g_t[i];
            if (can_run(t, now)) { switch_to(i); return; }
            if (t->state == T_BLOCKED && t->deadline && t->deadline < soon) soon = t->deadline;
        }
        if (soon == UINT64_MAX) deadlock();
        uint64_t ms = (soon - now) / 1000u; host_sleep(ms ? (uint32_t)(ms > 100 ? 100 : ms) : 1u);
    }
}
void rt_thread_yield(void)                                 /* let other threads that can run have a turn */
{
    if (g_alive <= 1) return;
    uint64_t now = rt_now_us();
    for (int k = 1; k < MAXT; ++k) {
        int i = (g_cur + k) % MAXT;
        if (can_run(&g_t[i], now)) { g_t[g_cur].state = T_READY; switch_to(i); return; }
    }
}
static void block_until(GThr* t, uint64_t deadline) { t->state = T_BLOCKED; t->deadline = deadline; reschedule(); t->state = T_READY; t->wn = 0; t->wcs = 0; t->deadline = 0; }

/* WaitForSingleObject / WaitForMultipleObjects: returns WAIT_OBJECT_0 + i or WAIT_TIMEOUT */
static int try_take(uint32_t n, const uint32_t* h, int all)
{
    if (all) {
        for (uint32_t i = 0; i < n; ++i) if (!obj_signaled(h[i])) return -1;
        for (uint32_t i = 0; i < n; ++i) { Event* e = ev_get(h[i]); if (e && !e->manual) e->signaled = 0; }
        return 0;
    }
    for (uint32_t i = 0; i < n; ++i) if (obj_signaled(h[i])) { Event* e = ev_get(h[i]); if (e && !e->manual) e->signaled = 0; return (int)i; }
    return -1;
}
static uint32_t wait_objs(CPU* c, uint32_t n, const uint32_t* h, int all, uint32_t ms)
{
    ensure_main(c);
    if (n > 64) n = 64;
    uint64_t dl = ms == INFINITE_MS ? 0 : rt_now_us() + (uint64_t)ms * 1000u;
    for (;;) {
        int r = try_take(n, h, all);
        if (r >= 0) return (uint32_t)r;
        if (ms == 0 || (dl && rt_now_us() >= dl)) return WAIT_TIMEOUT_;
        GThr* t = &g_t[g_cur]; t->wn = n; memcpy(t->wh, h, n * 4u); t->wall = (uint32_t)all;
        if (ms == INFINITE_MS && g_alive <= 1) {
            fprintf(stderr, "\nguest waits forever on an unsignaled object (no other guest thread is running)\n"); deadlock();
        }
        block_until(t, dl);
    }
}
IMP(WaitForSingleObject) { uint32_t h = IARG(c, 0); return wait_objs(c, 1, &h, 0, IARG(c, 1)); }
IMP(WaitForSingleObjectEx) { uint32_t h = IARG(c, 0); return wait_objs(c, 1, &h, 0, IARG(c, 1)); }
IMP(WaitForMultipleObjects)
{
    uint32_t n = IARG(c, 0), arr = IARG(c, 1), h[64];
    if (n > 64) n = 64;
    for (uint32_t i = 0; i < n; ++i) h[i] = LD32(arr + 4u * i);
    return wait_objs(c, n, h, IARG(c, 2) != 0, IARG(c, 3));
}
void rt_thread_sleep(uint32_t ms)                         /* Sleep, also for the runtime itself */
{
    if (g_alive <= 1) { if (ms) host_sleep(ms); return; }
    if (!ms) { rt_thread_yield(); return; }
    GThr* t = &g_t[g_cur]; t->wn = 0;
    block_until(t, rt_now_us() + (uint64_t)ms * 1000u);
}
IMP(Sleep) { ensure_main(c); rt_thread_sleep(IARG(c, 0)); return 0; }

IMP(CreateEventA)
{
    for (uint32_t i = 0; i < NEV; ++i) if (!g_ev[i].used) { g_ev[i].used = 1; g_ev[i].manual = IARG(c, 1) != 0; g_ev[i].signaled = IARG(c, 2) != 0; return EV_BASE + i; }
    return 0;
}
IMP(SetEvent) { Event* e = ev_get(IARG(c, 0)); if (e) e->signaled = 1; return 1; }
IMP(ResetEvent) { Event* e = ev_get(IARG(c, 0)); if (e) e->signaled = 0; return 1; }
IMP(PulseEvent) { Event* e = ev_get(IARG(c, 0)); if (e) e->signaled = 0; return 1; }   /* waiters only re-check when scheduled */

/* threads */
static void host_thread_main(void* p)
{
    GThr* t = p; int known = 0;
  for (;;) {
    sem_down(t->go);                                       /* first scheduled */
    if (!known && rt_thread_on_start) rt_thread_on_start((int)(t - g_t));   /* platform hook (Switch profiler) */
    known = 1;
    if (!setjmp(t->exit_jb)) { uint32_t a[1] = { t->param }; t->exit_code = rt_guest_call(&t->own, t->start, a, 1); }
    fprintf(stderr, "[thread] thread %d (start 0x%08x) exited with %u\n", (int)(t - g_t) + 1, t->start, t->exit_code);
    t->state = T_DONE; t->ended = ++g_ended; --g_alive;
    reschedule();                                          /* hands the baton on; the host thread stays for the slot's next guest thread */
  }
}
IMP(CreateThread)        /* (security, stack size, start, param, flags, &id) */
{
    ensure_main(c);
    uint32_t ssz = IARG(c, 1), start = IARG(c, 2), param = IARG(c, 3), flags = IARG(c, 4), pid = IARG(c, 5);
    if (ssz < (1u << 20)) ssz = 1u << 20;
    ssz = (ssz + 0xffffu) & ~0xffffu;
    int i = MAXT, done = 0, old = 0;                       /* use the slot of a finished thread again: closed, or the oldest of many (the game never closes the handle of the thread it starts for each level) */
    for (int k = 1; k < MAXT; ++k) if (g_t[k].state == T_DONE) { if (g_t[k].closed) i = k; ++done; if (!old || g_t[k].ended < g_t[old].ended) old = k; }
    if (i >= MAXT && done >= 3) i = old;
    if (i >= MAXT) { i = 1; while (i < MAXT && g_t[i].state != T_FREE) ++i; }
    if (i >= MAXT) { fprintf(stderr, "[thread] CreateThread: more than %d guest threads\n", MAXT); rt_last_error = 8; return 0; }
    GThr* t = &g_t[i]; int again = t->state == T_DONE; HSem go = t->go; uint32_t stack = t->stack, tib = t->tib, had = t->ssz, gen = t->gen;
    if (!again) { stack = tib = had = 0; go = 0; }
    if (had < ssz) { if (stack) rt_free(stack); stack = rt_malloc(ssz); } else ssz = had;
    if (!tib) tib = rt_malloc(0x2000);
    if (!stack || !tib) { t->stack = stack; t->ssz = stack ? ssz : 0; t->tib = tib; rt_last_error = 8; return 0; }
    memset(t, 0, sizeof *t); t->stack = stack; t->ssz = ssz; t->gen = again ? (gen + 1u) % ((TH_END - TH_BASE) / MAXT) : 0;
    memset(g_mem + tib, 0, 0x2000);
    ST32(tib + 0x00, 0xffffffffu); ST32(tib + 0x04, stack + ssz); ST32(tib + 0x08, stack); ST32(tib + 0x18, tib);
    ST32(tib + 0x20, 0x1000); ST32(tib + 0x24, (uint32_t)i + 1u); ST32(tib + 0x30, RT_PEB);
    rt_cpu_init(&t->own); t->own.fs_base = tib; t->own.r[4] = stack + ssz - 16u;
    t->cpu = &t->own; t->tib = tib; t->start = start; t->param = param; t->go = go ? go : sem_new();
    t->state = (flags & 4u) ? T_SUSPENDED : T_READY;       /* CREATE_SUSPENDED */
    ++g_alive;
    if (!again && !host_thread(t)) { t->state = T_FREE; --g_alive; rt_last_error = 8; return 0; }
    if (pid) ST32(pid, (uint32_t)i + 1u);
    fprintf(stderr, "[thread] CreateThread(start=0x%08x, param=0x%08x%s) -> thread %d\n", start, param, (flags & 4u) ? ", suspended" : "", i + 1);
    return TH_BASE + (uint32_t)i + MAXT * t->gen;
}
IMP(ResumeThread) { GThr* t = th_get(IARG(c, 0)); if (t && t->state == T_SUSPENDED) { t->state = T_READY; return 1; } return 0; }
IMP(SuspendThread) { UNUSED; return 0; }
IMP(SetThreadPriority) { UNUSED; return 1; }
IMP(SetPriorityClass) { UNUSED; return 1; }
IMP(GetCurrentThreadId) { ensure_main(c); return (uint32_t)g_cur + 1u; }
IMP(GetCurrentThread) { UNUSED; return 0xfffffffeu; }
IMP(GetExitCodeThread)
{
    GThr* t = th_get(IARG(c, 0)); uint32_t p = IARG(c, 1);
    if (!t || !p) return 0;
    ST32(p, t->state == T_DONE ? t->exit_code : 259u);    /* STILL_ACTIVE */
    return 1;
}
IMP(ExitThread)
{
    ensure_main(c);
    if (g_cur == 0) { fprintf(stderr, "\nExitThread called on the main thread\n"); abort(); }
    GThr* t = &g_t[g_cur]; t->exit_code = IARG(c, 0);
    longjmp(t->exit_jb, 1);
    return 0;
}
IMP(TerminateThread)
{
    GThr* t = th_get(IARG(c, 0));
    if (!t || t == &g_t[g_cur]) return 0;
    fprintf(stderr, "[thread] TerminateThread on thread %d is not supported (it keeps its state)\n", (int)(t - g_t) + 1);
    return 0;
}

/* critical sections: CRITICAL_SECTION {DebugInfo, LockCount +4, RecursionCount +8, OwningThread +12, LockSemaphore, SpinCount} */
IMP(InitializeCriticalSection) { uint32_t p = IARG(c, 0); memset(g_mem + p, 0, 24); ST32(p + 4, 0xffffffffu); return 0; }
IMP(DeleteCriticalSection) { UNUSED; return 0; }
IMP(EnterCriticalSection)
{
    uint32_t p = IARG(c, 0); ensure_main(c);
    uint32_t me = (uint32_t)g_cur + 1u;
    while (LD32(p + 12) && LD32(p + 12) != me) {
        if (g_alive <= 1) { fprintf(stderr, "\ncritical section 0x%08x held by finished thread %u\n", p, LD32(p + 12)); deadlock(); }
        GThr* t = &g_t[g_cur]; t->wn = 0; t->wcs = p; block_until(t, 0);
    }
    ST32(p + 12, me); ST32(p + 8, LD32(p + 8) + 1u); ST32(p + 4, LD32(p + 4) + 1u);
    return 0;
}
IMP(LeaveCriticalSection)
{
    uint32_t p = IARG(c, 0);
    if (LD32(p + 12) != rt_thread_current_id()) return 0;
    uint32_t r = LD32(p + 8) - 1u; ST32(p + 8, r); ST32(p + 4, LD32(p + 4) - 1u);
    if (!r) ST32(p + 12, 0);
    return 0;
}

#define K(name, pop) { "KERNEL32.dll", #name, imp_##name, pop }
const RtImpImpl rt_impls_thread[] = {
    K(WaitForSingleObject, 8), K(WaitForSingleObjectEx, 12), K(WaitForMultipleObjects, 16), K(Sleep, 4),
    K(CreateEventA, 16), K(SetEvent, 4), K(ResetEvent, 4), K(PulseEvent, 4),
    K(CreateThread, 24), K(ResumeThread, 4), K(SuspendThread, 4), K(SetThreadPriority, 8), K(SetPriorityClass, 8),
    K(GetCurrentThreadId, 0), K(GetCurrentThread, 0), K(GetExitCodeThread, 8), K(ExitThread, 4), K(TerminateThread, 8),
    K(InitializeCriticalSection, 4), K(DeleteCriticalSection, 4), K(EnterCriticalSection, 4), K(LeaveCriticalSection, 4),
};
const uint32_t rt_nimpls_thread = sizeof rt_impls_thread / sizeof rt_impls_thread[0];
