#define _GNU_SOURCE 1
// Guest environment: memory, PE loading, heap, thread block.
#include "rt.h"
#include <time.h>
#ifdef __SWITCH__
#include <malloc.h>
#endif
#ifdef _WIN32
#include <windows.h>
#elif !defined(__SWITCH__)
#include <sys/mman.h>
#endif

static uint32_t g_image_base;
static uint32_t g_str_top = RT_STRINGS + 0x1000;     /* first 4 KB of the string area is reserved for fixed items */

int rt_env_init(void)
{
#ifdef _WIN32
    g_mem = (uint8_t*)VirtualAlloc(NULL, RT_GUEST_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#elif defined(__SWITCH__)
    g_mem = (uint8_t*)aligned_alloc(1u << 16, RT_GUEST_SIZE);   /* no mmap on the Switch: zeroed heap memory */
    if (g_mem) memset(g_mem, 0, RT_GUEST_SIZE);
#else
    void* p = mmap(NULL, RT_GUEST_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    g_mem = (p == MAP_FAILED) ? NULL : (uint8_t*)p;
#endif
    if (!g_mem) { fprintf(stderr, "cannot reserve %u MB of guest memory\n", RT_GUEST_SIZE >> 20); return -1; }
    return 0;
}

uint32_t rt_image_base(void) { return g_image_base; }

static uint32_t g_image_size;
uint32_t rt_image_size(void) { return g_image_size; }

/* Parse just enough of a PE image to know where it wants to live. */
int rt_pe_info(const uint8_t* raw, size_t n, uint32_t* preferred, uint32_t* size, int* has_code)
{
    if (n < 0x200 || raw[0] != 'M' || raw[1] != 'Z') return -1;
    uint32_t pe = *(const uint32_t*)(raw + 0x3c);
    if ((size_t)pe + 0x100 > n || memcmp(raw + pe, "PE\0\0", 4)) return -1;
    *preferred = *(const uint32_t*)(raw + pe + 24 + 28);
    *size = *(const uint32_t*)(raw + pe + 24 + 56);
    uint32_t nsec = *(const uint16_t*)(raw + pe + 6), opt = *(const uint16_t*)(raw + pe + 20);
    if (has_code) { *has_code = 0; for (uint32_t i = 0; i < nsec; ++i) if (*(const uint32_t*)(raw + pe + 24 + opt + i * 40 + 36) & 0x20000000u) *has_code = 1; }
    return 0;
}

/* Map a PE image at `base` (0 = its preferred base) and apply base relocations if it is not at the preferred base. */
int rt_map_image(const uint8_t* raw, size_t n, uint32_t base, uint32_t* out_base, uint32_t* out_size, uint32_t* out_entry)
{
    uint32_t pref, imgsz;
    if (rt_pe_info(raw, n, &pref, &imgsz, NULL)) return -1;
    uint32_t pe = *(const uint32_t*)(raw + 0x3c);
    uint32_t nsec = *(const uint16_t*)(raw + pe + 6), opt = *(const uint16_t*)(raw + pe + 20), hdrs = *(const uint32_t*)(raw + pe + 24 + 60);
    uint32_t load = base ? base : pref;
    if (load < 0x100000u || (uint64_t)load + imgsz > RT_GUEST_SIZE) return -2;
    memcpy(g_mem + load, raw, hdrs < n ? hdrs : n);
    for (uint32_t i = 0; i < nsec; ++i) {
        const uint8_t* s = raw + pe + 24 + opt + i * 40;
        uint32_t vs = *(const uint32_t*)(s + 8), va = *(const uint32_t*)(s + 12), rs = *(const uint32_t*)(s + 16), ro = *(const uint32_t*)(s + 20);
        uint32_t span = (vs + 0xfffu) & ~0xfffu; if (rs < span) span = rs;
        if ((uint64_t)ro + span <= n && (uint64_t)va + span <= imgsz) memcpy(g_mem + load + va, raw + ro, span);
    }
    if (load != pref) {
        uint32_t rrva = *(const uint32_t*)(raw + pe + 24 + 96 + 5 * 8), rsz = *(const uint32_t*)(raw + pe + 24 + 96 + 5 * 8 + 4), delta = load - pref;
        for (uint32_t p = load + rrva, end = p + rsz; rrva && p + 8 <= end;) {
            uint32_t page = LD32(p), blk = LD32(p + 4);
            if (blk < 8) break;
            for (uint32_t o = 8; o + 2 <= blk; o += 2) { uint32_t ent = LD16(p + o); if ((ent >> 12) == 3) { uint32_t a = load + page + (ent & 0xfffu); ST32(a, LD32(a) + delta); } }
            p += blk;
        }
    }
    if (out_base) *out_base = load;
    if (out_size) *out_size = imgsz;
    if (out_entry) *out_entry = load + *(const uint32_t*)(raw + pe + 24 + 16);
    return 0;
}

int rt_load_pe(const char* path, uint32_t* entry)
{
    FILE* f = fopen(path, "rb");
    if (!f) { perror(path); return -1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* raw = (uint8_t*)malloc((size_t)n);
    if (!raw || fread(raw, 1, (size_t)n, f) != (size_t)n) { fclose(f); fprintf(stderr, "cannot read %s\n", path); return -1; }
    fclose(f);
    uint32_t base, size;
    int rc = rt_map_image(raw, (size_t)n, 0, &base, &size, entry);
    free(raw);
    if (rc) { fprintf(stderr, "%s: cannot map image (%s)\n", path, rc == -1 ? "not a PE file" : "does not fit the guest address space"); return -1; }
    g_image_base = base; g_image_size = size;
    return 0;
}

/* ---- guest heap ----
   One arena (RT_HEAP_BASE .. RT_GUEST_SIZE) cut into blocks of 16-byte units, each with a 16-byte header in front of the data:
   [block number][requested size][check word]. Everything else about a block (neighbours, free lists) is kept outside guest memory,
   so stray writes of the game cannot damage it. Free neighbours are joined at once. Free blocks are found in O(1) by size class
   (16 classes per power of two). Replaced power-of-two classes without joining (2026-12-12), which ran out of memory on the second
   level with large textures. */
typedef struct { uint32_t addr, size; uint32_t prev, next; uint32_t fprev, fnext; uint32_t state; } HBlk;   /* addr = header; state: 0 unused number, 1 free, 2 in use */
static HBlk* g_hb; static uint32_t g_hb_n = 1, g_hb_cap, g_hb_spare;      /* number 0 = none */
static uint32_t g_hbin[32][16], g_hfl; static uint16_t g_hsl[32];
static uint32_t g_hused, g_hpeak, g_hcount;
#define HMAGIC 0x50414548u
static void h_class(uint32_t sz, int* f, int* s) { int k = 31 - __builtin_clz(sz); *f = k; *s = (int)((sz >> (k - 4)) & 15u); }
static uint32_t h_num(void)
{
    uint32_t i = g_hb_spare;
    if (i) { g_hb_spare = g_hb[i].fnext; return i; }
    if (g_hb_n >= g_hb_cap) {
        uint32_t cap = g_hb_cap ? g_hb_cap * 2 : 1u << 16; HBlk* p = (HBlk*)realloc(g_hb, cap * sizeof *p);
        if (!p) return 0;
        g_hb = p; g_hb_cap = cap;
    }
    return g_hb_n++;
}
static void h_link(uint32_t i)
{
    int f, s; h_class(g_hb[i].size, &f, &s);
    uint32_t h = g_hbin[f][s]; g_hb[i].state = 1; g_hb[i].fprev = 0; g_hb[i].fnext = h; if (h) g_hb[h].fprev = i;
    g_hbin[f][s] = i; g_hsl[f] |= (uint16_t)(1u << s); g_hfl |= 1u << f;
}
static void h_unlink(uint32_t i)
{
    int f, s; h_class(g_hb[i].size, &f, &s); HBlk* b = &g_hb[i];
    if (b->fprev) g_hb[b->fprev].fnext = b->fnext; else g_hbin[f][s] = b->fnext;
    if (b->fnext) g_hb[b->fnext].fprev = b->fprev;
    if (!g_hbin[f][s]) { g_hsl[f] &= (uint16_t)~(1u << s); if (!g_hsl[f]) g_hfl &= ~(1u << f); }
}
static void h_drop(uint32_t i) { g_hb[i].state = 0; g_hb[i].fnext = g_hb_spare; g_hb_spare = i; }
/* cut block i after `size` bytes; returns the number of the rest (not in a free list), 0 = not cut */
static uint32_t h_cut(uint32_t i, uint32_t size)
{
    if (g_hb[i].size - size < 32u) return 0;
    uint32_t r = h_num(); if (!r) return 0;
    HBlk *b = &g_hb[i], *q = &g_hb[r];
    q->addr = b->addr + size; q->size = b->size - size; q->prev = i; q->next = b->next; q->state = 2; if (b->next) g_hb[b->next].prev = r;
    b->next = r; b->size = size;
    return r;
}
static void h_release(uint32_t i)            /* join with free neighbours and put into a free list */
{
    uint32_t n = g_hb[i].next, p = g_hb[i].prev;
    if (n && g_hb[n].state == 1) { h_unlink(n); g_hb[i].size += g_hb[n].size; g_hb[i].next = g_hb[n].next; if (g_hb[i].next) g_hb[g_hb[i].next].prev = i; h_drop(n); }
    if (p && g_hb[p].state == 1) { h_unlink(p); g_hb[p].size += g_hb[i].size; g_hb[p].next = g_hb[i].next; if (g_hb[p].next) g_hb[g_hb[p].next].prev = p; h_drop(i); i = p; }
    h_link(i);
}
static uint32_t h_largest(void)
{
    uint32_t m = 0; if (!g_hfl) return 0;
    int f = 31 - __builtin_clz(g_hfl), s = 31 - __builtin_clz((uint32_t)g_hsl[f]);
    for (uint32_t i = g_hbin[f][s]; i; i = g_hb[i].fnext) if (g_hb[i].size > m) m = g_hb[i].size;
    return m;
}
static uint32_t h_take(uint32_t size)        /* a block of at least `size` bytes, out of its free list; 0 = none */
{
    int f, s; uint32_t want = size + (1u << (27 - __builtin_clz(size))) - 1u;      /* round up to a class where every block fits */
    h_class(want, &f, &s);
    uint32_t m = g_hsl[f] & (0xffffu << s), i = 0;
    if (!m) { uint32_t fm = f < 31 ? g_hfl & ~((2u << f) - 1u) : 0; if (fm) { f = __builtin_ctz(fm); m = g_hsl[f]; } }
    if (m) i = g_hbin[f][__builtin_ctz(m)];
    else { h_class(size, &f, &s); for (i = g_hbin[f][s]; i && g_hb[i].size < size; i = g_hb[i].fnext) { } }       /* nearly full: look in the class itself */
    if (i) { h_unlink(i); g_hb[i].state = 2; }
    return i;
}
static uint32_t h_done(uint32_t i, uint32_t n)
{
    uint32_t a = g_hb[i].addr; ST32(a, i); ST32(a + 4, n); ST32(a + 8, i ^ HMAGIC); ST32(a + 12, 0);
    g_hused += g_hb[i].size; ++g_hcount; if (g_hused > g_hpeak) g_hpeak = g_hused;
    return a + 16u;
}
static uint32_t h_alloc(uint32_t n, uint32_t align)
{
    if (!g_hb) { uint32_t i = h_num(); if (!i) return 0; memset(&g_hb[i], 0, sizeof(HBlk)); g_hb[i].addr = RT_HEAP_BASE; g_hb[i].size = RT_GUEST_SIZE - RT_HEAP_BASE; h_link(i); }
    if (n == 0) n = 1;
    uint32_t size = n < RT_GUEST_SIZE ? ((n + 15u) & ~15u) + 16u : 0, i = size ? h_take(align ? size + align + 32u : size) : 0;
    if (!i) {
        static int told; if (told++ < 5) fprintf(stderr, "[memory] the game asked for %u bytes: none left (%u of %u MB in use, largest free block %u KB)\n", n, g_hused >> 20, (RT_GUEST_SIZE - RT_HEAP_BASE) >> 20, h_largest() >> 10);
        return 0;
    }
    if (align) {                                  /* leave a free block in front so that the data starts at a multiple of `align` */
        uint32_t a = g_hb[i].addr, d = (a + 16u + 32u + align - 1u) / align * align - 16u - a, r = (a + 16u) % align ? h_cut(i, d) : 0;
        if (r) { h_release(i); i = r; }
    }
    uint32_t r = h_cut(i, size); if (r) h_release(r);
    return h_done(i, n);
}
static uint32_t h_find(uint32_t a)
{
    if (a < RT_HEAP_BASE + 16u || a >= RT_GUEST_SIZE || (a & 15u)) return 0;
    uint32_t i = LD32(a - 16);
    return i && i < g_hb_n && LD32(a - 8) == (i ^ HMAGIC) && g_hb[i].state == 2 && g_hb[i].addr == a - 16u ? i : 0;
}
uint32_t rt_malloc(uint32_t n) { return h_alloc(n, 0); }
void rt_free(uint32_t a)
{
    if (!a) return;
    uint32_t i = h_find(a);
    if (!i) { static int told; if (told++ < 10) fprintf(stderr, "[memory] 0x%08x given back, but it is not a block in use (ignored)\n", a); return; }
    g_hused -= g_hb[i].size; --g_hcount; ST32(a - 8, 0); h_release(i);
}
uint32_t rt_msize(uint32_t a) { uint32_t i = h_find(a); return i ? LD32(a - 12) : 0; }
uint32_t rt_valloc(uint32_t n) { if (!n) return 0; uint32_t sz = (n + 0xfffu) & ~0xfffu, a = h_alloc(sz, 0x1000u); if (a) memset(g_mem + a, 0, sz); return a; }
void rt_vfree(uint32_t a) { if (h_find(a)) rt_free(a); }
void rt_heap_log(void)
{
#ifdef __SWITCH__
    struct mallinfo mi = mallinfo(); size_t nat = mi.uordblks, tot = mi.arena;
    fprintf(stderr, "[memory] game: %u of %u MB in %u blocks (most so far %u MB, largest free block %u MB); the app itself: %u MB (%u MB taken from the console)\n", g_hused >> 20, (RT_GUEST_SIZE - RT_HEAP_BASE) >> 20, g_hcount, g_hpeak >> 20, h_largest() >> 20, (unsigned)(nat >> 20), (unsigned)(tot >> 20));
#else
    fprintf(stderr, "[memory] game: %u of %u MB in %u blocks (most so far %u MB, largest free block %u MB)\n", g_hused >> 20, (RT_GUEST_SIZE - RT_HEAP_BASE) >> 20, g_hcount, g_hpeak >> 20, h_largest() >> 20);
#endif
}
int rt_heap_check(void)                          /* for the unit test: 0 = the bookkeeping is consistent */
{
    uint32_t i, at = RT_HEAP_BASE, used = 0, nfree = 0, p = 0; if (!g_hb) return 0;
    for (i = 1; i < g_hb_n && !(g_hb[i].state && g_hb[i].addr == RT_HEAP_BASE); ++i) { }
    for (; i && i < g_hb_n; p = i, i = g_hb[i].next) { HBlk* b = &g_hb[i]; if (b->addr != at || b->prev != p || !b->state || (p && b->state == 1 && g_hb[p].state == 1)) return 1; at += b->size; if (b->state == 2) used += b->size; else ++nfree; }
    if (at != RT_GUEST_SIZE || used != g_hused) return 2;
    for (int f = 0; f < 32; ++f) for (int s = 0; s < 16; ++s) for (i = g_hbin[f][s]; i; i = g_hb[i].fnext) { if (g_hb[i].state != 1) return 3; --nfree; }
    return nfree ? 4 : 0;
}

uint32_t rt_new_cstring(const char* s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, a = g_str_top;
    if (a + n > RT_STRINGS + 0x2000) return 0;
    memcpy(g_mem + a, s, n); g_str_top += (n + 3u) & ~3u;
    return a;
}

void rt_thread_init(CPU* c)
{
    memset(g_mem + RT_TIB, 0, 0x2000);
    ST32(RT_TIB + 0x00, 0xffffffffu);                       /* end of SEH chain */
    ST32(RT_TIB + 0x04, RT_STACK_TOP);
    ST32(RT_TIB + 0x08, RT_STACK_TOP - RT_STACK_SIZE);
    ST32(RT_TIB + 0x18, RT_TIB);
    ST32(RT_TIB + 0x20, 0x1000);                            /* process id */
    ST32(RT_TIB + 0x24, 1);                                 /* thread id */
    ST32(RT_TIB + 0x30, RT_PEB);
    ST32(RT_PEB + 0x08, g_image_base);
    c->fs_base = RT_TIB;
    c->r[4] = RT_STACK_TOP - 16u;
}

uint64_t rt_now_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    return (uint64_t)(t.QuadPart / f.QuadPart) * 1000000ull + (uint64_t)(t.QuadPart % f.QuadPart) * 1000000ull / (uint64_t)f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000u;
#endif
}

/* Wall clock, microseconds since 1970: the date when the program started plus the running clock. The game's speed-cheat test (cshell 100792a0) compares
   GetTickCount with ftime and has the player kicked when they differ by more than a fifth, so both must come from one clock with the same precision
   (time() has whole seconds only). */
uint64_t rt_wall_us(void)
{
    static uint64_t base; if (!base) base = (uint64_t)time(NULL) * 1000000ull - rt_now_us();
    return base + rt_now_us();
}
