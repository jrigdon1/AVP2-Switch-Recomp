// Unit test for cooperative guest threads (runtime/rt_thread.c): CreateThread, events, waits, Sleep, thread handles,
// exit codes, ExitThread, per-thread TLS and critical sections. The thread procs are fake "lifted" guest functions
// that call the KERNEL32 implementations on their own CPU state, like lifted code does.
// Build (MSYS2): gcc -std=gnu11 -O1 -w -Iruntime -o unit_thread tests/imports/unit_thread.c runtime/rt.c runtime/rt_env.c
//                runtime/rt_imports.c runtime/rt_bind.c runtime/rt_files.c runtime/rt_win.c runtime/rt_dinput.c
//                runtime/rt_render.c runtime/rt_hostwin.c runtime/rt_thread.c -lm -lgdi32 -luser32
// Run:           ./unit_thread <empty scratch dir>
#include "rt.h"
#include <stdarg.h>

static int bad;
static void check(const char* what, int ok) { printf("  %-56s %s\n", what, ok ? "ok" : "FAIL"); fflush(stdout); bad += !ok; }
static RtImpFn find(const char* name, uint32_t* pop)
{
    const RtImplTable t[] = { { rt_impls_thread, &rt_nimpls_thread }, { rt_impls_files, &rt_nimpls_files }, { rt_impls_win, &rt_nimpls_win }, { rt_impls, &rt_nimpls } };
    for (int k = 0; k < 4; ++k) for (uint32_t i = 0; i < *t[k].n; ++i)
        if (!strcasecmp(t[k].t[i].dll, "KERNEL32.dll") && !strcmp(t[k].t[i].name, name)) { *pop = t[k].t[i].pop; return t[k].t[i].fn; }
    fprintf(stderr, "no implementation for %s\n", name); exit(1);
}
/* call a KERNEL32 implementation on CPU c with the stack laid out like a real call */
static uint32_t k32(CPU* c, const char* name, int n, ...)
{
    uint32_t pop; RtImpFn fn = find(name, &pop);
    va_list ap; va_start(ap, n);
    uint32_t esp = c->r[4];
    c->r[4] -= 4u + 4u * (uint32_t)n; ST32(c->r[4], 0xdeadbeefu);
    for (int i = 0; i < n; ++i) ST32(c->r[4] + 4u + 4u * (uint32_t)i, va_arg(ap, uint32_t));
    va_end(ap);
    uint32_t r = fn(c);
    c->r[4] = esp;
    return r;
}
#define INF 0xffffffffu
#define TIMEOUT 0x102u

/* shared block in guest memory: [0] started event, [1] stop event, [2] counter, [3] tls slot, [4] tls seen by thread,
   [5] critical section address, [6] event log index, [7..] log */
static uint32_t S;
#define SV(i) (S + 4u * (uint32_t)(i))
static void logv(uint32_t v) { uint32_t n = LD32(SV(6)); ST32(SV(7 + n), v); ST32(SV(6), n + 1); }

/* poller: like cshell's 0x11056fd0 - signal "started", then work + Sleep until the stop event is set */
static void poller(CPU* c)
{
    uint32_t s = IARG(c, 0);
    k32(c, "SetEvent", 1, LD32(s));
    ST32(s + 16, k32(c, "TlsGetValue", 1, LD32(s + 12)));     /* a new thread's TLS slot reads 0 */
    k32(c, "TlsSetValue", 2, LD32(s + 12), 9u);
    while (k32(c, "WaitForSingleObject", 2, LD32(s + 4), 0u) == TIMEOUT) { ST32(s + 8, LD32(s + 8) + 1); k32(c, "Sleep", 1, 10u); }
    c->r[0] = 42; c->r[4] += 8;                                /* stdcall, 1 arg */
}
/* holds the critical section across a Sleep, so the main thread must wait for it */
static void holder(CPU* c)
{
    uint32_t s = IARG(c, 0), cs = LD32(s + 20);
    k32(c, "EnterCriticalSection", 1, cs); logv(1);
    k32(c, "Sleep", 1, 30u);
    logv(2); k32(c, "LeaveCriticalSection", 1, cs);
    c->r[0] = 0; c->r[4] += 8;
}
static void exiter(CPU* c) { k32(c, "ExitThread", 1, 5u); logv(99); c->r[0] = 1; c->r[4] += 8; }   /* logv never runs */

#define F_POLL 0x00401000u
#define F_HOLD 0x00401100u
#define F_EXIT 0x00401200u
const RtFunc rt_funcs[] = { { F_POLL, poller }, { F_HOLD, holder }, { F_EXIT, exiter } };
const uint32_t rt_nfuncs = 3;
const RtFuncName rt_func_names[] = { { F_POLL, "poller" }, { F_HOLD, "holder" }, { F_EXIT, "exiter" } };
const uint32_t rt_nfunc_names = 3;
const RtImport rt_imports[] = { { 0, "x", "x" } };
const uint32_t rt_nimports = 0;

int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: unit_thread <scratch dir>\n"); return 2; }
    rt_set_game_root(argv[1]);
    if (rt_env_init()) return 1;
    static CPU cpu; CPU* c = &cpu;
    rt_cpu_init(c); rt_thread_init(c);
    rt_bind_imports();
    S = rt_malloc(256); memset(g_mem + S, 0, 256);

    check("main thread id 1", k32(c, "GetCurrentThreadId", 0) == 1);
    uint32_t started = k32(c, "CreateEventA", 4, 0u, 0u, 0u, 0u), stop = k32(c, "CreateEventA", 4, 0u, 1u, 0u, 0u);
    ST32(SV(0), started); ST32(SV(1), stop);
    uint32_t slot = k32(c, "TlsAlloc", 0); ST32(SV(3), slot); ST32(SV(4), 0xAAAAu);
    k32(c, "TlsSetValue", 2, slot, 7u);
    check("WaitForSingleObject(unsignaled, 0) -> WAIT_TIMEOUT", k32(c, "WaitForSingleObject", 2, started, 0u) == TIMEOUT);

    uint32_t tid = rt_malloc(4);
    uint32_t th = k32(c, "CreateThread", 6, 0u, 0u, F_POLL, S, 0u, tid);
    check("CreateThread -> handle, thread id 2", th != 0 && LD32(tid) == 2);
    check("the new thread has not run yet (cooperative)", LD32(SV(2)) == 0);
    check("WaitForSingleObject(started, INFINITE) runs the thread", k32(c, "WaitForSingleObject", 2, started, INF) == 0);
    check("  auto-reset event consumed by the wait", k32(c, "WaitForSingleObject", 2, started, 0u) == TIMEOUT);
    check("thread's TLS slot read 0; main's still reads 7", LD32(SV(4)) == 0 && k32(c, "TlsGetValue", 1, slot) == 7);
    uint32_t ec = rt_malloc(4);
    check("GetExitCodeThread -> STILL_ACTIVE", k32(c, "GetExitCodeThread", 2, th, ec) == 1 && LD32(ec) == 259);
    check("waiting on a running thread times out", k32(c, "WaitForSingleObject", 2, th, 20u) == TIMEOUT);
    uint32_t n0 = LD32(SV(2));
    k32(c, "Sleep", 1, 60u);
    check("Sleep lets the poller loop (counter grows)", LD32(SV(2)) > n0);
    uint32_t base = LD32(SV(2));
    for (int i = 0; i < 3; ++i) rt_thread_yield();
    check("rt_thread_yield only runs threads whose Sleep is due", LD32(SV(2)) <= base + 1);
    k32(c, "SetEvent", 1, stop);
    check("stop + wait on the thread handle -> it finishes", k32(c, "WaitForSingleObject", 2, th, INF) == 0);
    check("GetExitCodeThread -> 42", k32(c, "GetExitCodeThread", 2, th, ec) == 1 && LD32(ec) == 42);
    check("manual-reset stop event stays signaled", k32(c, "WaitForSingleObject", 2, stop, 0u) == 0 && k32(c, "WaitForSingleObject", 2, stop, 0u) == 0);

    /* critical section held by another thread across a Sleep */
    uint32_t cs = rt_malloc(24); ST32(SV(5), cs);
    k32(c, "InitializeCriticalSection", 1, cs);
    uint32_t th2 = k32(c, "CreateThread", 6, 0u, 0u, F_HOLD, S, 4u, 0u);           /* CREATE_SUSPENDED */
    k32(c, "Sleep", 1, 10u);
    check("CREATE_SUSPENDED thread does not run before ResumeThread", LD32(SV(6)) == 0);
    check("ResumeThread -> previous count 1", k32(c, "ResumeThread", 1, th2) == 1);
    k32(c, "Sleep", 1, 5u);                                                         /* holder enters, then sleeps 30 ms */
    check("holder owns the critical section", LD32(SV(6)) == 1 && LD32(cs + 12) == 3);
    k32(c, "EnterCriticalSection", 1, cs); logv(3);
    check("EnterCriticalSection waited for the holder to leave", LD32(SV(6)) == 3 && LD32(SV(7)) == 1 && LD32(SV(8)) == 2 && LD32(SV(9)) == 3);
    check("  recursive enter by the owner", (k32(c, "EnterCriticalSection", 1, cs), LD32(cs + 8)) == 2 && LD32(cs + 12) == 1);
    k32(c, "LeaveCriticalSection", 1, cs); k32(c, "LeaveCriticalSection", 1, cs);
    check("  released after two leaves", LD32(cs + 12) == 0 && LD32(cs + 8) == 0);
    check("WaitForMultipleObjects(all) on two finished threads", k32(c, "WaitForMultipleObjects", 4, 2u, (ST32(SV(40), th), ST32(SV(41), th2), SV(40)), 1u, INF) == 0);

    uint32_t th3 = k32(c, "CreateThread", 6, 0u, 0u, F_EXIT, S, 0u, 0u);
    check("ExitThread ends a thread with its code", k32(c, "WaitForSingleObject", 2, th3, INF) == 0 && k32(c, "GetExitCodeThread", 2, th3, ec) == 1
          && LD32(ec) == 5 && LD32(SV(6)) == 3);
    uint32_t e3 = k32(c, "CreateEventA", 4, 0u, 0u, 0u, 0u);
    check("WaitForMultipleObjects(any) picks the signaled one", (k32(c, "SetEvent", 1, e3), ST32(SV(40), stop), ST32(SV(41), e3),
          k32(c, "WaitForMultipleObjects", 4, 2u, SV(40), 0u, 0u)) == 0);

    /* closed handles give their slots back: far more threads and events than there are slots (64 and 256) */
    int good = 0; uint32_t used0 = 0, old = 0;
    for (int i = 0; i < 1000; ++i) {
        uint32_t ev = k32(c, "CreateEventA", 4, 0u, 0u, 0u, 0u), t = k32(c, "CreateThread", 6, 0u, 0u, F_EXIT, S, 0u, 0u);
        if (i % 3 == 0) { if (k32(c, "WaitForSingleObject", 2, t, INF) != 0 || (old && k32(c, "WaitForSingleObject", 2, old, INF) != 0)) t = 0; if (i == 300) old = t; }   /* never closed, as the game does; an old handle still reads as finished */
        else if (i & 1) k32(c, "CloseHandle", 1, t);                                /* closed while it still runs */
        else if (k32(c, "WaitForSingleObject", 2, t, INF) == 0 && k32(c, "GetExitCodeThread", 2, t, ec) == 1 && LD32(ec) == 5) k32(c, "CloseHandle", 1, t);
        else t = 0;
        k32(c, "Sleep", 1, 0u);
        good += ev != 0 && t != 0; k32(c, "CloseHandle", 1, ev);
        uint32_t m = rt_malloc(0x10000); if (i == 10) used0 = m; if (m) rt_free(m); if (i > 10 && m > used0 + 0x400000u) good = -1000;
    }
    check("1000 threads and events, opened and closed", good == 1000);
    printf(bad ? "%d FAILED\n" : "ALL OK\n", bad);
    return bad ? 1 : 0;
}
