// Differential test of two lifter versions: every lifted function of a module is run as written by the old and by the new lifter on
// the same random registers, x87 stack and (small, wrapped) guest memory; registers, memory, live x87 registers, the status word and what is passed
// to every call must come out identical. Calls are replaced by a stub. Built and run by liftdiff.sh.
#include "rt_diff.h"
#include <setjmp.h>
uint8_t* g_mem; uint32_t rt_fcw24; long g_ticks; uint32_t g_garb; jmp_buf g_jb;
extern const RtFunc old_funcs[], new_funcs[]; extern const uint32_t old_nfuncs;
typedef struct { uint32_t addr, r[8], top, fsw, df, garb; double fp[8]; } Call;
static Call* g_log; static int g_nlog, g_ilog, g_new, g_bad; static uint64_t g_seed; static char g_why[200];
#define MAXLOG 4000
static uint64_t mix(uint64_t x) { x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 27; x *= 0x94d049bb133111ebull; return x ^ (x >> 31); }
static uint64_t rs; static uint32_t rnd(void) { rs += 0x9e3779b97f4a7c15ull; return (uint32_t)(mix(rs) >> 16); }
static uint32_t rword(void)
{
    uint32_t k = rnd() % 16; float f;
    if (k < 4) return rnd() % 8; if (k < 6) return rnd() % 300; if (k < 8) return -(rnd() % 20); if (k < 11) return (rnd() % MSIZE) & ~3u;
    if (k < 15) { f = ((float)(int32_t)rnd()) / (float)(1u << (rnd() % 31)); uint32_t u; memcpy(&u, &f, 4); return u; } return rnd();
}
void diff_bail(int why) { longjmp(g_jb, why); }
static int same(double a, double b) { return (a != a && b != b) || memcmp(&a, &b, 8) == 0; }
static int cmpfp(const double* a, uint32_t garb, const double* b) { for (int i = 0; i < 8; ++i) if (!(garb >> i & 1) && !same(a[i], b[i])) return i + 1; return 0; }
static void call_stub(CPU* c, uint32_t addr)
{
    Call k; k.addr = addr; memcpy(k.r, c->r, 32); k.top = c->top; k.fsw = c->fsw; k.df = c->df; k.garb = g_garb; memcpy(k.fp, c->fp, 64);
    if (!g_new) { if (g_nlog == MAXLOG) longjmp(g_jb, 9); g_log[g_nlog++] = k; }
    else {
        if (g_ilog == MAXLOG) longjmp(g_jb, 9);
        if (g_ilog >= g_nlog) { g_bad = 1; sprintf(g_why, "extra call to %08x", addr); longjmp(g_jb, 8); }
        Call* o = &g_log[g_ilog++]; int f = cmpfp(o->fp, o->garb, k.fp);
        if (o->addr != addr || memcmp(o->r, k.r, 32) || o->top != k.top || o->fsw != k.fsw || o->df != k.df || f)
            { g_bad = 1; sprintf(g_why, "state at call %d to %08x (x87 %d, top %u/%u)", g_ilog, addr, f, o->top, k.top); longjmp(g_jb, 8); }
        k.garb = o->garb;
    }
    uint64_t s = mix(g_seed ^ addr ^ ((uint64_t)(g_new ? g_ilog : g_nlog) << 32));
    for (int i = 0; i < 3; ++i) { s = mix(s + 1); c->r[i] = (s & 3) == 0 ? (uint32_t)(s >> 8) % 4 : (s & 3) == 1 ? 0 : (uint32_t)(s >> 8) % MSIZE; }
    for (int i = 0; i < 8; ++i) if (k.garb >> i & 1) { s = mix(s + 1); c->fp[i] = (double)(int32_t)s / 1024.0; }
    g_garb = 0; c->r[4] += 4; s = mix(s + 1); if (s & 1) c->top = (c->top - 1) & 7; s = mix(s + 1); rt_set_eflags(c, (uint32_t)s & 0x8D5u);
}
void rt_call_from(CPU* c, uint32_t a, uint32_t site) { (void)site; call_stub(c, a); }
void rt_bad_jump(CPU* c, uint32_t va, uint32_t t) { longjmp(g_jb, 3); } void rt_trap(CPU* c, uint32_t va) { longjmp(g_jb, 4); }
void rt_fell_off(CPU* c, uint32_t va) { longjmp(g_jb, 5); } void rt_unsupported(CPU* c, uint32_t va) { longjmp(g_jb, 6); }
static void run1(const RtFunc* f, int isnew, CPU* c, const uint8_t* m0, int* why)
{
    static CPU cc; cc = *c; memcpy(g_mem, m0, MSIZE + 64); g_ticks = 20000; g_garb = 0; g_new = isnew; g_ilog = 0; if (!isnew) g_nlog = 0;
    *why = setjmp(g_jb); if (!*why) f->fn(&cc); *c = cc;
}
int main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IONBF, 0); int iters = argc > 1 ? atoi(argv[1]) : 20, fails = 0; uint64_t full = 0, cut = 0, runs = 0, trap = 0;
    g_mem = malloc(MSIZE + 64); uint8_t* m0 = malloc(MSIZE + 64), *m1 = malloc(MSIZE + 64); g_log = malloc(sizeof(Call) * MAXLOG);
    for (uint32_t i = 0; i < old_nfuncs; ++i) {
        if (old_funcs[i].addr != new_funcs[i].addr) { printf("tables differ\n"); return 1; }
        for (int it = 0; it < iters; ++it) {
            rs = mix(((uint64_t)old_funcs[i].addr << 20) + (uint64_t)it); g_seed = rs;
            if (it % 4 == 0) for (uint32_t k = 0; k < MSIZE + 64; k += 4) { uint32_t w = rword(); memcpy(m0 + k, &w, 4); }
            CPU a; memset(&a, 0, sizeof a); for (int r = 0; r < 8; ++r) a.r[r] = rword(); a.r[4] = MSIZE / 2 + (rnd() % 256) * 4;
            a.fcw = (rnd() % 8 ? 0x27Fu : 0x07Fu) | (rnd() % 4 ? 0 : 0xC00u); a.top = rnd() % 8; a.fsw = rnd() & 0x4700u; a.df = 0;
            for (int r = 0; r < 8; ++r) { float f = (float)(int32_t)rnd() / (float)(1u << (rnd() % 31)); a.fp[r] = f; } rt_set_eflags(&a, rnd() & 0x8D5u);
            CPU b = a; int wa, wb; g_bad = 0; run1(&old_funcs[i], 0, &a, m0, &wa); memcpy(m1, g_mem, MSIZE + 64); uint32_t garb = g_garb;
            run1(&new_funcs[i], 1, &b, m0, &wb); runs++;
            if (!g_bad && wa == wb && (wa == 1 || wa == 9)) { cut++; continue; }           // ran out of steps in both: calls up to there were compared
            int f;
            if (g_bad) ; else if (wa != wb) { g_bad = 1; sprintf(g_why, "ends differently: %d / %d", wa, wb); }
            else if (memcmp(m1, g_mem, MSIZE + 64)) { uint32_t k = 0; while (m1[k] == g_mem[k]) ++k; g_bad = 1; sprintf(g_why, "memory at %x", k); }
            else if (!wa && memcmp(a.r, b.r, 32)) { g_bad = 1; sprintf(g_why, "registers"); }
            else if (!wa && (a.top != b.top || a.fsw != b.fsw || a.df != b.df || a.fcw != b.fcw)) { g_bad = 1; sprintf(g_why, "x87 state top %u/%u fsw %x/%x", a.top, b.top, a.fsw, b.fsw); }
            else if (!wa && (f = cmpfp(a.fp, garb, b.fp))) { g_bad = 1; sprintf(g_why, "x87 register %d: %g / %g", f - 1, a.fp[f - 1], b.fp[f - 1]); }
            if (g_bad) { if (fails++ < 25) printf("f_%08x iteration %d: %s\n", old_funcs[i].addr, it, g_why); break; }
            if (wa) trap++; else full++;
        }
    }
    printf("%u functions, %llu runs: %llu complete, %llu ended in a trap or unknown jump, %llu cut off; %d functions differ\n", old_nfuncs, (unsigned long long)runs,
        (unsigned long long)full, (unsigned long long)trap, (unsigned long long)cut, fails);
    return fails != 0;
}
