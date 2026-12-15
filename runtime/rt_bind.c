// Import binding and dispatch (host side only; the differential tests do not need this).
#include "rt.h"

#define MAX_IMPORTS 2048
static RtImpFn g_fn[MAX_IMPORTS];
static uint32_t g_pop[MAX_IMPORTS];
static const char* g_dll[MAX_IMPORTS];
static const char* g_name[MAX_IMPORTS];
static uint32_t g_total;
static uint32_t g_ring[32], g_ring_n;                    /* the last 32 import calls */
int rt_trace = -1;                                        /* AVP2_TRACE=1 logs every import call; AVP2_TRACE=after:<dll> starts when LoadLibraryA loads <dll> */

static void dump_recent(void)
{
    uint32_t n = g_ring_n < 32 ? g_ring_n : 32;
    fprintf(stderr, "recent imports (oldest first):\n");
    for (uint32_t i = 0; i < n; ++i) { uint32_t idx = g_ring[(g_ring_n - n + i) & 31]; fprintf(stderr, "  %s!%s\n", g_dll[idx], g_name[idx]); }
}

static int same_name(const char* a, const char* b)       /* case-insensitive */
{
    for (; *a && *b; ++a, ++b) { char x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return 0; }
    return *a == *b;
}

uint32_t rt_null_import(CPU* c) { (void)c; return 0; }

static void dispatch(CPU* c, uint32_t idx)
{
    if (idx >= g_total || !g_fn[idx]) {
        fprintf(stderr, "\nMISSING IMPORT called: %s!%s\n", idx < g_total ? g_dll[idx] : "?", idx < g_total ? g_name[idx] : "?");
        rt_backtrace(c);
        fflush(stderr);
        abort();
    }
    g_ring[g_ring_n++ & 31] = idx;
    if (rt_trace < 0) { const char* t = getenv("AVP2_TRACE"); rt_trace = t && strncmp(t, "after:", 6) != 0; }
    if (rt_trace > 0) fprintf(stderr, "[imp] %s!%s(%08x, %08x, %08x, %08x)\n", g_dll[idx], g_name[idx], LD32(c->r[4] + 4), LD32(c->r[4] + 8), LD32(c->r[4] + 12), LD32(c->r[4] + 16));
    c->r[0] = g_fn[idx](c);
    c->r[4] += 4u + g_pop[idx];
}

uint32_t rt_register_hostfn(const char* name, RtImpFn fn, uint32_t pop)
{
    if (g_total >= MAX_IMPORTS) return 0;
    uint32_t i = g_total++;
    g_fn[i] = fn; g_pop[i] = pop; g_dll[i] = "(host)"; g_name[i] = name;
    rt_import_count = g_total;
    return RT_IMPORT_BASE + 16u * i;
}

/* Bind one IAT slot to a new dispatch index. Returns 0 = bound, 1 = generic Miles stub, 2 = missing. */
static int bind_one(const RtImport* im, const char* module)
{
    static const RtImplTable tables[] = { { rt_impls_thread, &rt_nimpls_thread }, { rt_impls_ddraw, &rt_nimpls_ddraw }, { rt_impls_files, &rt_nimpls_files }, { rt_impls_win, &rt_nimpls_win }, { rt_impls_net, &rt_nimpls_net }, { rt_impls_audio, &rt_nimpls_audio }, { rt_impls, &rt_nimpls } };
    const char* dll = same_name(im->dll, "WS2_32.dll") && im->name[0] == '#' ? "WSOCK32.dll" : im->dll;       /* by number both libraries hold the same functions */
    if (g_total >= MAX_IMPORTS) return 2;
    uint32_t i = g_total++;
    ST32(im->iat_va, RT_IMPORT_BASE + 16u * i);
    g_fn[i] = 0; g_pop[i] = 0; g_dll[i] = im->dll; g_name[i] = im->name;
    for (unsigned t = 0; t < sizeof tables / sizeof tables[0] && !g_fn[i]; ++t)
        for (uint32_t j = 0; j < *tables[t].n; ++j)
            if (same_name(tables[t].t[j].dll, dll) && same_name(tables[t].t[j].name, im->name)) { g_fn[i] = tables[t].t[j].fn; g_pop[i] = tables[t].t[j].pop; break; }
    if (g_fn[i]) return 0;
    /* Miles Sound System: every _AIL_*@N function that has no specific implementation becomes a "no sound device" stub */
    if (same_name(im->dll, "mss32.dll") && im->name[0] == '_') {
        const char* at = strchr(im->name, '@');
        if (at) { g_fn[i] = rt_null_import; g_pop[i] = (uint32_t)atoi(at + 1); return 1; }
    }
    if (module) fprintf(stderr, "  %s: import %s!%s not implemented yet\n", module, im->dll, im->name);
    return 2;
}

void rt_bind_module_imports(const RtImport* imports, uint32_t n, const char* module)
{
    uint32_t cnt[3] = { 0, 0, 0 };
    for (uint32_t i = 0; i < n; ++i) ++cnt[bind_one(&imports[i], module)];
    rt_import_count = g_total;
    fprintf(stderr, "%s imports: %u bound to host implementations, %u Miles stubs, %u not implemented yet\n", module, cnt[0], cnt[1], cnt[2]);
}

void rt_bind_imports(void)
{
    uint32_t cnt[3] = { 0, 0, 0 };
    g_total = 0;
    for (uint32_t i = 0; i < rt_nimports; ++i) ++cnt[bind_one(&rt_imports[i], NULL)];
    rt_import_count = g_total;
    rt_import_dispatch = dispatch;
    rt_describe_addr = rt_module_describe;
    rt_dump_hook = dump_recent;
    fprintf(stderr, "imports: %u bound to host implementations, %u Miles functions stubbed as 'no sound device', %u not implemented yet\n", cnt[0], cnt[1], cnt[2]);
}
