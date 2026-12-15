#include <string.h>
#include "rt.h"

uint8_t* g_mem; uint32_t rt_fcw24;

static struct { uint32_t addr; RtFn fn; } g_host[512];
static int g_nhost;
/* rt_call: target address -> host code, direct mapped (function entries and registered stubs never change once they are found;
   guest threads run one at a time, so no locking). Cleared when a stub is registered. */
#define CALLC 8192u
static struct { uint32_t addr; RtFn fn; } g_callc[CALLC];
#define CALLC_IX(a) (((a) ^ ((a) >> 13)) & (CALLC - 1u))

void rt_register_host(uint32_t addr, RtFn fn)
{
    if (g_nhost < 512) { g_host[g_nhost].addr = addr; g_host[g_nhost].fn = fn; ++g_nhost; }
    memset(g_callc, 0, sizeof g_callc);
}

uint32_t rt_last_site;
const char* (*rt_describe_addr)(uint32_t);
void (*rt_dump_hook)(void);
uint32_t rt_import_count;
void (*rt_import_dispatch)(CPU*, uint32_t);

/* ---- lifted DLL modules ---- */
#define MAX_LIFTED 16
static const RtLiftedModule* g_lifted[MAX_LIFTED];
static int g_nlifted;
void rt_register_lifted(const RtLiftedModule* m) { if (g_nlifted < MAX_LIFTED) g_lifted[g_nlifted++] = m; }
const RtLiftedModule* rt_find_lifted(const char* dll)
{
    for (int i = 0; i < g_nlifted; ++i) {
        const char *a = g_lifted[i]->name, *b = dll;
        for (; *a && *b; ++a, ++b) { char x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) break; }
        if (!*a && !*b) return g_lifted[i];
    }
    return NULL;
}
/* Function table that covers addr: the exe's, or a lifted module's (by address range). */
static void table_for(uint32_t addr, const RtFunc** t, uint32_t* n, const RtFuncName** nt, uint32_t* nn)
{
    for (int i = 0; i < g_nlifted; ++i)
        if (addr >= g_lifted[i]->base && addr - g_lifted[i]->base < g_lifted[i]->size) {
            *t = g_lifted[i]->funcs; *n = g_lifted[i]->nfuncs; *nt = g_lifted[i]->names; *nn = g_lifted[i]->nnames; return;
        }
    *t = rt_funcs; *n = rt_nfuncs; *nt = rt_func_names; *nn = rt_nfunc_names;
}
/* Index of the function with the greatest entry <= addr (exact: entry == addr), or -1. */
static int find_func(const RtFunc* t, uint32_t n, uint32_t addr, int exact)
{
    int lo = 0, hi = (int)n - 1, best = -1;
    while (lo <= hi) { int mid = (lo + hi) / 2; if (t[mid].addr <= addr) { best = mid; lo = mid + 1; } else hi = mid - 1; }
    if (best >= 0 && exact && t[best].addr != addr) return -1;
    return best;
}

RtFn rt_lifted_fn(uint32_t addr)                   /* the lifted function at addr even when rt_register_host overrides it (NULL: none) */
{
    const RtFunc* t; uint32_t n; const RtFuncName* nt; uint32_t nn;
    table_for(addr, &t, &n, &nt, &nn);
    int i = find_func(t, n, addr, 1);
    return i >= 0 ? t[i].fn : NULL;
}

const char* rt_func_name(uint32_t entry)
{
    const RtFunc* t; uint32_t n; const RtFuncName* nt; uint32_t nn;
    table_for(entry, &t, &n, &nt, &nn);
    int lo = 0, hi = (int)nn - 1;
    while (lo <= hi) { int mid = (lo + hi) / 2; uint32_t a = nt[mid].addr; if (a == entry) return nt[mid].name; if (a < entry) lo = mid + 1; else hi = mid - 1; }
    return NULL;
}

/* Does the code just before `v` look like a call instruction (so that v is plausibly a return address)? */
static int looks_like_return(uint32_t v)
{
    if (v < 0x1000u || v >= RT_GUEST_SIZE) return 0;
    if (LD8(v - 5) == 0xE8) return 1;                                   /* call rel32 */
    for (uint32_t k = 2; k <= 7; ++k)                                   /* call r/m: FF /2 with 0-5 bytes of modrm/sib/disp */
        if (LD8(v - k) == 0xFF && ((LD8(v - k + 1) >> 3) & 7u) == 2) return 1;
    return 0;
}

void rt_backtrace(CPU* c)
{
    if (!c || rt_nfuncs == 0) return;
    fprintf(stderr, "guest call stack (heuristic scan of the guest stack, innermost first; esp=0x%08x):\n", c->r[4]);
    uint32_t shown = 0;
    for (uint32_t a = c->r[4]; a < RT_STACK_TOP && a < c->r[4] + 32768u && shown < 28; a += 4) {
        uint32_t v = LD32(a);
        const RtFunc* t; uint32_t n; const RtFuncName* nt; uint32_t nn;
        table_for(v, &t, &n, &nt, &nn);
        if (!n || v < t[0].addr || v > t[n - 1].addr + 0x8000u || !looks_like_return(v)) continue;
        int best = find_func(t, n, v, 0);
        if (best < 0) continue;
        const char* nm = rt_func_name(t[best].addr);
        const char* mod = (t == rt_funcs) ? "" : rt_describe_addr ? rt_describe_addr(v) : "";
        fprintf(stderr, "  [esp+0x%04x] returns to 0x%08x = function 0x%08x +0x%x  %s%s%s\n", a - c->r[4], v, t[best].addr, v - t[best].addr,
                nm ? nm : "", *mod ? "  in " : "", mod);
        ++shown;
    }
    if (!shown) fprintf(stderr, "  (no return addresses found)\n");
    if (rt_dump_hook) rt_dump_hook();
    fflush(stderr);
}

void rt_call(CPU* c, uint32_t addr)
{
    uint32_t h = CALLC_IX(addr);
    if (g_callc[h].addr == addr && g_callc[h].fn) { g_callc[h].fn(c); return; }
    if (rt_import_dispatch && addr >= RT_IMPORT_BASE && addr < RT_IMPORT_BASE + 16u * rt_import_count && ((addr - RT_IMPORT_BASE) & 15u) == 0) {
        rt_import_dispatch(c, (addr - RT_IMPORT_BASE) / 16u);
        return;
    }
    for (int i = 0; i < g_nhost; ++i)
        if (g_host[i].addr == addr) { RtFn fn = g_host[i].fn; g_callc[h].addr = addr; g_callc[h].fn = fn; fn(c); return; }
    {
        const RtFunc* t; uint32_t n; const RtFuncName* nt; uint32_t nn;
        table_for(addr, &t, &n, &nt, &nn);
        int i = find_func(t, n, addr, 1);
        if (i >= 0) { RtFn fn = t[i].fn; g_callc[h].addr = addr; g_callc[h].fn = fn; fn(c); return; }
    }
    { const char* d = rt_describe_addr ? rt_describe_addr(addr) : NULL;
      fprintf(stderr, "rt_call: no guest function or host stub at 0x%08x%s%s (last indirect call/jump site: 0x%08x)\n", addr, d ? " = " : "", d ? d : "", rt_last_site); }
    rt_backtrace(c);
    abort();
}

void rt_unsupported(CPU* c, uint32_t va) { fprintf(stderr, "unsupported instruction executed at 0x%08x\n", va); rt_backtrace(c); abort(); }
void rt_bad_jump(CPU* c, uint32_t va, uint32_t t) { fprintf(stderr, "indirect jump at 0x%08x to unexpected target 0x%08x\n", va, t); rt_backtrace(c); abort(); }
void rt_trap(CPU* c, uint32_t va) { fprintf(stderr, "guest trap (int3/ud2/hlt) at 0x%08x\n", va); rt_backtrace(c); abort(); }
void rt_fell_off(CPU* c, uint32_t va) { fprintf(stderr, "control fell off recovered code at 0x%08x\n", va); rt_backtrace(c); abort(); }


void rt_call_from(CPU* c, uint32_t addr, uint32_t site) { rt_last_site = site; rt_call(c, addr); }

/* Calls a guest stdcall/cdecl function from a host import stub, below the stub's own frame, and restores the
   registers a callee may clobber that the stub's caller expects preserved (esp, ebx, ebp, esi, edi). */
uint32_t rt_guest_call(CPU* c, uint32_t fn, const uint32_t* args, int n)
{
    uint32_t esp = c->r[4], ebx = c->r[3], ebp = c->r[5], esi = c->r[6], edi = c->r[7];
    c->r[4] -= 4u + 4u * (uint32_t)n;
    ST32(c->r[4], 0xdeadca11u);
    for (int i = 0; i < n; ++i) ST32(c->r[4] + 4u + 4u * (uint32_t)i, args[i]);
    rt_call(c, fn);
    uint32_t r = c->r[0];
    c->r[4] = esp; c->r[3] = ebx; c->r[5] = ebp; c->r[6] = esi; c->r[7] = edi;
    return r;
}
