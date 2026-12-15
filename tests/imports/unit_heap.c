// Stress test of the guest heap (runtime/rt_env.c): random sizes, every block filled with its own pattern and checked when freed,
// page-aligned blocks, exhaustion, and the bookkeeping walked through regularly. Needs no game files.
// gcc -std=gnu11 -O2 -w -Iruntime -o .tmp/unit_heap.exe tests/imports/unit_heap.c runtime/rt_env.c
#include "rt.h"
uint8_t* g_mem;
typedef struct { uint32_t a, n; uint8_t v; int big; } B;
static B b[60000]; static int nb, bad;
static uint32_t rs = 12345; static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static void drop(int i) { for (uint32_t k = 0; k < b[i].n; k += b[i].n > 4096 ? 97 : 1) if (g_mem[b[i].a + k] != b[i].v) { ++bad; break; } if (g_mem[b[i].a + b[i].n - 1] != b[i].v || (!b[i].big && rt_msize(b[i].a) != b[i].n)) ++bad; if (b[i].big) rt_vfree(b[i].a); else rt_free(b[i].a); b[i] = b[--nb]; }
int main(void)
{
    if (rt_env_init()) return 1;
    uint32_t fails = 0, misal = 0, cons = 0, nz = 0;
    for (int op = 0; op < 3000000; ++op) {
        int grow = (op / 250000) % 2 == 0 ? 60 : 42;
        if ((int)(rnd() % 100) < grow && nb < 60000) {
            uint32_t r = rnd() % 100, n = r < 70 ? rnd() % 400 + 1 : r < 95 ? rnd() % 20000 + 1 : rnd() % 400000 + 1; int big = rnd() % 200 == 0;
            uint32_t a = big ? rt_valloc(n) : rt_malloc(n);
            if (!a) { ++fails; for (int k = 0; k < 2000 && nb; ++k) drop(rnd() % nb); continue; }
            if (big ? a & 4095 : a & 15) ++misal;
            if (big) for (uint32_t k = 0; k < n; k += 61) if (g_mem[a + k]) { ++nz; break; }
            b[nb] = (B){ a, n, (uint8_t)rnd(), big }; memset(g_mem + a, b[nb].v, n); ++nb;
        } else if (nb) drop(rnd() % nb);
        if (op % 100000 == 0 && rt_heap_check()) { printf("check %d at %d\n", rt_heap_check(), op); ++cons; }
    }
    rt_heap_log();
    uint32_t hole = b[0].a; while (nb) drop(nb - 1);
    rt_free(hole);                                          /* twice: must be ignored */
    uint32_t all = rt_malloc(RT_GUEST_SIZE - RT_HEAP_BASE - 32u - 16u * 1024 * 1024);      /* everything joined again? */
    printf("overwritten %d, misaligned %u, not zeroed %u, inconsistent %u, full %u times, whole arena again: %s\n", bad, misal, nz, cons, fails, all ? "yes" : "NO");
    puts(!bad && !misal && !nz && !cons && all && !rt_heap_check() ? "ALL OK" : "FAILED"); return 0;
}
