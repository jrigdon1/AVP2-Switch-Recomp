// avp2recomp runtime: guest CPU state, guest memory access, lazy-flag evaluation, helper ops.
// Generated code includes this header. Plain C11 so it builds with devkitA64 and host gcc/clang.
#ifndef AVP2_RT_H
#define AVP2_RT_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define RT_INLINE static inline __attribute__((always_inline))

typedef struct CPU {
    uint32_t r[8];                 /* eax ecx edx ebx esp ebp esi edi (x86 register numbers) */
    /* lazy flags: the flags are a function of the last flag-setting operation */
    uint32_t cc_kind, cc_sz, cc_a, cc_b, cc_res, cc_cf;
    uint32_t df;                   /* direction flag, 0 or 1 */
    uint32_t fs_base;              /* emulated TIB base */
    /* x87: register stack (as doubles), TOP, control word, condition codes C0..C3 kept at their status-word bit positions */
    double fp[8]; uint32_t top, fcw, fsw;
} CPU;
static inline void rt_cpu_init(CPU* c) { memset(c, 0, sizeof *c); c->fcw = 0x27Fu; /* Win32 CRT default: 53-bit precision */ }

/* ---- guest memory: guest address == offset into g_mem ---- */
#ifdef RT_LIFTED
extern uint8_t* const g_mem;       /* set before any lifted code runs: lets the compiler keep it in a register */
#else
extern uint8_t* g_mem;
#endif
RT_INLINE uint32_t LD8(uint32_t a)  { return g_mem[a]; }
RT_INLINE uint32_t LD16(uint32_t a) { uint16_t v; memcpy(&v, g_mem + a, 2); return v; }
RT_INLINE uint32_t LD32(uint32_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }
RT_INLINE void ST8(uint32_t a, uint32_t v)  { g_mem[a] = (uint8_t)v; }
RT_INLINE void ST16(uint32_t a, uint32_t v) { uint16_t x = (uint16_t)v; memcpy(g_mem + a, &x, 2); }
RT_INLINE void ST32(uint32_t a, uint32_t v) { memcpy(g_mem + a, &v, 4); }

/* ---- function table (generated) and dispatch ---- */
typedef void (*RtFn)(CPU*);
typedef struct { uint32_t addr; RtFn fn; } RtFunc;
typedef struct { uint32_t addr; const char* name; } RtFuncName;      /* generated: recomp_names.c (decomp symbols) */
extern const RtFuncName rt_func_names[];
extern const uint32_t rt_nfunc_names;
extern const RtFunc rt_funcs[];
extern const uint32_t rt_nfuncs;
void rt_call(CPU* c, uint32_t addr);
void rt_call_from(CPU* c, uint32_t addr, uint32_t site);   /* same, remembers the calling instruction for diagnostics */
extern uint32_t rt_last_site;                    /* guest call by address (indirect calls, imports) */
void rt_register_host(uint32_t addr, RtFn fn);          /* bind a guest address to a native implementation */
RtFn rt_lifted_fn(uint32_t addr);                        /* the lifted function itself, ignoring rt_register_host */
void rt_unsupported(CPU* c, uint32_t va) __attribute__((noreturn));
void rt_bad_jump(CPU* c, uint32_t va, uint32_t target) __attribute__((noreturn));
void rt_trap(CPU* c, uint32_t va) __attribute__((noreturn));
void rt_fell_off(CPU* c, uint32_t va) __attribute__((noreturn));
#define RT_UNSUPPORTED(c, va) rt_unsupported((c), (va))


/* ---- guest environment (rt_env.c) ---- */
#define RT_GUEST_SIZE   0x30000000u   /* 768 MB of guest address space */
#define RT_HEAP_BASE    0x13800000u   /* arena behind HeapAlloc / VirtualAlloc, right after the last DLL (d3d.ren at 0x13000000): 456 MB */
#define RT_STACK_TOP    0x0f000000u   /* main-thread stack grows down from here */
#define RT_STACK_SIZE   0x00800000u
#define RT_TIB          0x00060000u   /* emulated thread information block (fs base) */
#define RT_PEB          0x00061000u
#define RT_STRINGS      0x00062000u   /* static strings: command line, module path, environment block */
#define RT_IMPORT_BASE  0x00080000u   /* magic addresses written into IAT slots: base + 16*index */

typedef struct { uint32_t iat_va; const char* dll; const char* name; } RtImport;   /* generated: recomp_imports.c */
extern const RtImport rt_imports[];
extern const uint32_t rt_nimports;

/* A DLL lifted with --lift-module: generated recomp_module.c registers it at startup (constructor). LoadLibraryA
   maps the DLL at `base` (the address it was lifted for), binds its imports and runs its DllMain. */
typedef struct {
    const char* name; uint32_t base, size, timestamp;
    const RtFunc* funcs; uint32_t nfuncs;
    const RtImport* imports; uint32_t nimports;
    const RtFuncName* names; uint32_t nnames;
} RtLiftedModule;
void rt_register_lifted(const RtLiftedModule* m);
const RtLiftedModule* rt_find_lifted(const char* dll_name);   /* case-insensitive file name, NULL if not lifted */
void rt_bind_module_imports(const RtImport* imports, uint32_t n, const char* module);

typedef uint32_t (*RtImpFn)(CPU*);                       /* host import: args at [esp+4+4*i], result in return value */
typedef struct { const char* dll; const char* name; RtImpFn fn; uint32_t pop; } RtImpImpl;   /* pop = bytes the callee removes (stdcall) */
extern const RtImpImpl rt_impls[];                         /* rt_imports.c */
extern const uint32_t rt_nimpls;

int      rt_env_init(void);                                /* reserve guest memory */
int      rt_load_pe(const char* path, uint32_t* entry_va); /* map the original exe at its preferred base */
void     rt_bind_imports(void);                            /* fill every IAT slot with a magic address bound to a host function */
void     rt_thread_init(CPU* c);                           /* stack, TIB/PEB, fs base */
uint32_t rt_image_base(void);
uint32_t rt_malloc(uint32_t n);  void rt_free(uint32_t a);  uint32_t rt_msize(uint32_t a);  uint32_t rt_valloc(uint32_t n);  void rt_vfree(uint32_t a);  void rt_heap_log(void);  int rt_heap_check(void);
void rt_set_command_line(const char* s);                  /* string returned by GetCommandLineA */
uint32_t rt_new_cstring(const char* s);                    /* copy a host string into the guest string area / heap */
uint64_t rt_now_us(void);
uint64_t rt_wall_us(void);
extern uint32_t rt_import_count;                           /* rt.c: dispatch hook installed by rt_bind.c */
extern void (*rt_import_dispatch)(CPU*, uint32_t);
extern uint32_t rt_last_error;
extern int rt_trace;                                       /* rt_bind.c: import-call tracing on (>0), off (0), undecided (-1) */
void     rt_set_game_root(const char* dir);                /* host directory that C:\avp2\ maps to */
void rt_set_game_shared(const char* dir);
const char* rt_game_root(void);
uint32_t rt_register_hostfn(const char* name, RtImpFn fn, uint32_t pop);   /* new magic address for a host function (GetProcAddress) */
uint32_t rt_guest_call(CPU* c, uint32_t fn, const uint32_t* args, int n);   /* call guest code from a host stub (rt.c) */
uint32_t rt_DirectInputCreateA(CPU* c);                       /* rt_dinput.c: fake DirectInput 7 (keyboard + mouse, no events yet) */
uint32_t rt_rend_RenderDLLSetup(CPU* c); uint32_t rt_rend_GetSupportedModes(CPU* c); uint32_t rt_rend_FreeModeList(CPU* c);   /* rt_render.c: host stand-in for d3d.ren */
uint32_t rt_find_resource(uint32_t hmod, uint32_t name, uint32_t type, uint32_t* size);   /* guest address of resource data, 0 if absent */
uint32_t rt_map_guest_path(uint32_t gpath, char* out, size_t outn);   /* rt_files.c: Win32 path -> host path */
uint32_t rt_null_import(CPU* c);                           /* returns 0 */
uint32_t rt_load_string(uint32_t hmod, uint32_t id, uint32_t buf, uint32_t cch);   /* string-table lookup in a loaded module (0 = the exe) */
uint32_t rt_image_size(void);
int      rt_pe_info(const uint8_t* raw, size_t n, uint32_t* preferred, uint32_t* size, int* has_code);
int      rt_map_image(const uint8_t* raw, size_t n, uint32_t base, uint32_t* out_base, uint32_t* out_size, uint32_t* out_entry);
const char* rt_module_describe(uint32_t addr);             /* "module X +0xN" if addr lies inside a loaded DLL, else NULL */
extern const char* (*rt_describe_addr)(uint32_t);
void rt_backtrace(CPU* c);                                  /* heuristic guest call stack from the guest stack contents */
extern void (*rt_dump_hook)(void);                          /* prints the recent import calls (installed by rt_bind.c) */
const char* rt_func_name(uint32_t entry);
typedef struct { const RtImpImpl* t; const uint32_t* n; } RtImplTable;
extern const RtImpImpl rt_impls_files[]; extern const uint32_t rt_nimpls_files;
extern const RtImpImpl rt_impls_win[];   extern const uint32_t rt_nimpls_win;
extern const RtImpImpl rt_impls_net[];   extern const uint32_t rt_nimpls_net;    /* rt_net.c: WSOCK32 */
void     rt_net_exit(void);
void     rt_thread_sleep(uint32_t ms);             /* rt_thread.c: the calling guest thread sleeps, others run */
extern const RtImpImpl rt_impls_thread[]; extern const uint32_t rt_nimpls_thread;   /* rt_thread.c: threads, events, waits, Sleep, critical sections */
extern const RtImpImpl rt_impls_audio[];  extern const uint32_t rt_nimpls_audio;    /* rt_audio.c: Miles Sound System */
extern const RtImpImpl rt_impls_ddraw[];  extern const uint32_t rt_nimpls_ddraw;    /* rt_ddraw.c: DDRAW.dll (DirectDraw 7 / Direct3D 7 for the lifted d3d.ren) */
void     rt_thread_yield(void);                  /* rt_thread.c: let other guest threads that can run have a turn */
void     rt_thread_close(uint32_t h);             /* CloseHandle on an event or a thread: its slot can be used again */
void     rt_thread_tls_clear(uint32_t slot);
uint32_t rt_thread_current_id(void);
#define IARG(c, i) LD32((c)->r[4] + 4u + 4u * (uint32_t)(i))

/* ---- lazy flags ---- */
enum { CC_EFLAGS = 0, CC_ADD, CC_SUB, CC_LOGIC, CC_INC, CC_DEC, CC_SHL, CC_SHR, CC_SAR, CC_ADC, CC_SBB };
#define EF_CF 0x001u
#define EF_PF 0x004u
#define EF_AF 0x010u
#define EF_ZF 0x040u
#define EF_SF 0x080u
#define EF_OF 0x800u

RT_INLINE uint32_t rt_mask(uint32_t n) { return n >= 32 ? 0xffffffffu : ((1u << n) - 1u); }
RT_INLINE uint32_t rt_parity8(uint32_t v) { return (uint32_t)(__builtin_popcount(v & 0xffu) & 1) ^ 1u; }  /* 1 = even parity */

RT_INLINE uint32_t cc_eflags_v(uint32_t kind, uint32_t n, uint32_t a, uint32_t b, uint32_t res, uint32_t cf)
{
    uint32_t m = rt_mask(n);
    a &= m; b &= m; res &= m;
    uint32_t sf = (res >> (n - 1)) & 1u, zf = (res == 0), pf = rt_parity8(res);
    uint32_t af = ((a ^ b ^ res) >> 4) & 1u, c = 0, of = 0;
    switch (kind) {
    case CC_EFLAGS: return a;                                  /* a holds a ready eflags image */
    case CC_ADD:   c = res < a;  of = ((~(a ^ b) & (a ^ res)) >> (n - 1)) & 1u; break;
    case CC_SUB:   c = a < b;    of = (((a ^ b) & (a ^ res)) >> (n - 1)) & 1u; break;
    case CC_LOGIC: af = 0; break;
    case CC_INC:   c = cf & 1u;  of = ((~(a ^ b) & (a ^ res)) >> (n - 1)) & 1u; break;
    case CC_DEC:   c = cf & 1u;  of = (((a ^ b) & (a ^ res)) >> (n - 1)) & 1u; break;
    case CC_ADC:   c = cf & 1u;  of = ((~(a ^ b) & (a ^ res)) >> (n - 1)) & 1u; break;
    case CC_SBB:   c = cf & 1u;  of = (((a ^ b) & (a ^ res)) >> (n - 1)) & 1u; break;
    case CC_SHL:   c = cf & 1u;  of = sf ^ c; af = 0; break;
    case CC_SHR:   c = cf & 1u;  of = (a >> (n - 1)) & 1u; af = 0; break;
    case CC_SAR:   c = cf & 1u;  of = 0; af = 0; break;
    }
    return c | (pf << 2) | (af << 4) | (zf << 6) | (sf << 7) | (of << 11);
}

RT_INLINE uint32_t cc_cond_v(uint32_t ef, uint32_t cc)
{
    uint32_t cf = ef & 1u, pf = (ef >> 2) & 1u, zf = (ef >> 6) & 1u, sf = (ef >> 7) & 1u, of = (ef >> 11) & 1u, r = 0;
    switch (cc >> 1) {
    case 0: r = of; break;
    case 1: r = cf; break;
    case 2: r = zf; break;
    case 3: r = cf | zf; break;
    case 4: r = sf; break;
    case 5: r = pf; break;
    case 6: r = sf != of; break;
    default: r = zf | (sf != of); break;
    }
    return (cc & 1u) ? !r : r;
}
#define CC_COND(k, sz, a, b, r, cf, cc) cc_cond_v(cc_eflags_v((k), (sz), (a), (b), (r), (cf)), (cc))
#define CC_CF(k, sz, a, b, r, cf)       (cc_eflags_v((k), (sz), (a), (b), (r), (cf)) & 1u)
#define CPU_EFLAGS(c) cc_eflags_v((c)->cc_kind, (c)->cc_sz, (c)->cc_a, (c)->cc_b, (c)->cc_res, (c)->cc_cf)
#define CPU_COND(c, cc) cc_cond_v(CPU_EFLAGS(c), (cc))
#define CPU_CF(c) (CPU_EFLAGS(c) & 1u)

RT_INLINE void rt_set_eflags(CPU* c, uint32_t ef) { c->cc_kind = CC_EFLAGS; c->cc_sz = 32; c->cc_a = ef; c->cc_b = c->cc_res = c->cc_cf = 0; }
RT_INLINE void rt_set_cf(CPU* c, uint32_t cf) { rt_set_eflags(c, (CPU_EFLAGS(c) & ~EF_CF) | (cf & 1u)); }
/* flags after mul/imul: CF=OF=cf, SF/ZF/PF from the (truncated) result */
RT_INLINE void rt_set_cfof(CPU* c, uint32_t cf, uint32_t res, uint32_t n)
{
    uint32_t m = rt_mask(n); res &= m;
    rt_set_eflags(c, (cf ? (EF_CF | EF_OF) : 0u) | (rt_parity8(res) << 2) | ((res == 0) << 6) | (((res >> (n - 1)) & 1u) << 7));
}

/* ---- shifts / rotates ---- */
RT_INLINE uint32_t rt_sext(uint32_t v, uint32_t n) { return n == 32 ? v : (n == 16 ? (uint32_t)(int32_t)(int16_t)v : (uint32_t)(int32_t)(int8_t)v); }
RT_INLINE uint32_t rt_shl_res(uint32_t a, uint32_t c, uint32_t n) { return (a << c) & rt_mask(n); }
RT_INLINE uint32_t rt_shl_cf(uint32_t a, uint32_t c, uint32_t n)  { return c > n ? 0u : (a >> (n - c)) & 1u; }
RT_INLINE uint32_t rt_shr_res(uint32_t a, uint32_t c, uint32_t n) { (void)n; return a >> c; }
RT_INLINE uint32_t rt_shr_cf(uint32_t a, uint32_t c, uint32_t n)  { return c > n ? 0u : (a >> (c - 1)) & 1u; }
RT_INLINE uint32_t rt_sar_res(uint32_t a, uint32_t c, uint32_t n) { return (uint32_t)((int32_t)rt_sext(a, n) >> c) & rt_mask(n); }
RT_INLINE uint32_t rt_sar_cf(uint32_t a, uint32_t c, uint32_t n)  { return (uint32_t)((int32_t)rt_sext(a, n) >> (c - 1)) & 1u; }

/* variable-count versions: flags untouched when count&31 == 0 (they write cpu->cc_*; lifter spills first) */
RT_INLINE uint32_t rt_shl(CPU* c, uint32_t a, uint32_t cnt, uint32_t n)
{
    cnt &= 31u; a &= rt_mask(n); if (!cnt) return a;
    uint32_t r = rt_shl_res(a, cnt, n);
    c->cc_kind = CC_SHL; c->cc_sz = n; c->cc_a = a; c->cc_b = 0; c->cc_res = r; c->cc_cf = rt_shl_cf(a, cnt, n);
    return r;
}
RT_INLINE uint32_t rt_shr(CPU* c, uint32_t a, uint32_t cnt, uint32_t n)
{
    cnt &= 31u; a &= rt_mask(n); if (!cnt) return a;
    uint32_t r = rt_shr_res(a, cnt, n);
    c->cc_kind = CC_SHR; c->cc_sz = n; c->cc_a = a; c->cc_b = 0; c->cc_res = r; c->cc_cf = rt_shr_cf(a, cnt, n);
    return r;
}
RT_INLINE uint32_t rt_sar(CPU* c, uint32_t a, uint32_t cnt, uint32_t n)
{
    cnt &= 31u; a &= rt_mask(n); if (!cnt) return a;
    uint32_t r = rt_sar_res(a, cnt, n);
    c->cc_kind = CC_SAR; c->cc_sz = n; c->cc_a = a; c->cc_b = 0; c->cc_res = r; c->cc_cf = rt_sar_cf(a, cnt, n);
    return r;
}
RT_INLINE uint32_t rt_rol(CPU* c, uint32_t v, uint32_t cnt, uint32_t n)
{
    uint32_t cc = cnt & 31u, m = rt_mask(n); v &= m; if (!cc) return v;
    uint32_t k = cc % n, r = k ? (((v << k) | (v >> (n - k))) & m) : v, cf = r & 1u, of = ((r >> (n - 1)) & 1u) ^ cf;
    rt_set_eflags(c, (CPU_EFLAGS(c) & ~(EF_CF | EF_OF)) | cf | (of << 11));
    return r;
}
RT_INLINE uint32_t rt_ror(CPU* c, uint32_t v, uint32_t cnt, uint32_t n)
{
    uint32_t cc = cnt & 31u, m = rt_mask(n); v &= m; if (!cc) return v;
    uint32_t k = cc % n, r = k ? (((v >> k) | (v << (n - k))) & m) : v, cf = (r >> (n - 1)) & 1u, of = cf ^ ((r >> (n - 2)) & 1u);
    rt_set_eflags(c, (CPU_EFLAGS(c) & ~(EF_CF | EF_OF)) | cf | (of << 11));
    return r;
}
RT_INLINE uint32_t rt_shld32(CPU* c, uint32_t d, uint32_t s, uint32_t cnt)
{
    cnt &= 31u; if (!cnt) return d;
    uint32_t r = (d << cnt) | (s >> (32 - cnt));
    c->cc_kind = CC_SHL; c->cc_sz = 32; c->cc_a = d; c->cc_b = 0; c->cc_res = r; c->cc_cf = (d >> (32 - cnt)) & 1u;
    return r;
}
RT_INLINE uint32_t rt_shrd32(CPU* c, uint32_t d, uint32_t s, uint32_t cnt)
{
    cnt &= 31u; if (!cnt) return d;
    uint32_t r = (d >> cnt) | (s << (32 - cnt));
    c->cc_kind = CC_SHR; c->cc_sz = 32; c->cc_a = d; c->cc_b = 0; c->cc_res = r; c->cc_cf = (d >> (cnt - 1)) & 1u;
    return r;
}

/* ---- multiply / divide (implicit-operand forms) ---- */
RT_INLINE void rt_div_fault(CPU* c) { (void)c; fprintf(stderr, "guest divide error\n"); abort(); }
RT_INLINE void rt_mul32(CPU* c, uint32_t s)  { uint64_t p = (uint64_t)c->r[0] * s; c->r[0] = (uint32_t)p; c->r[2] = (uint32_t)(p >> 32); rt_set_cfof(c, c->r[2] != 0, c->r[0], 32); }
RT_INLINE void rt_imul32(CPU* c, uint32_t s) { int64_t p = (int64_t)(int32_t)c->r[0] * (int32_t)s; c->r[0] = (uint32_t)p; c->r[2] = (uint32_t)((uint64_t)p >> 32); rt_set_cfof(c, p != (int64_t)(int32_t)c->r[0], c->r[0], 32); }
RT_INLINE void rt_mul16(CPU* c, uint32_t s)  { uint32_t p = (c->r[0] & 0xffffu) * (s & 0xffffu); c->r[0] = (c->r[0] & 0xffff0000u) | (p & 0xffffu); c->r[2] = (c->r[2] & 0xffff0000u) | (p >> 16); rt_set_cfof(c, (p >> 16) != 0, p, 16); }
RT_INLINE void rt_imul16(CPU* c, uint32_t s) { int32_t p = (int32_t)(int16_t)c->r[0] * (int32_t)(int16_t)s; c->r[0] = (c->r[0] & 0xffff0000u) | ((uint32_t)p & 0xffffu); c->r[2] = (c->r[2] & 0xffff0000u) | (((uint32_t)p >> 16) & 0xffffu); rt_set_cfof(c, p != (int32_t)(int16_t)p, (uint32_t)p, 16); }
RT_INLINE void rt_mul8(CPU* c, uint32_t s)   { uint32_t p = (c->r[0] & 0xffu) * (s & 0xffu); c->r[0] = (c->r[0] & 0xffff0000u) | p; rt_set_cfof(c, (p >> 8) != 0, p, 8); }
RT_INLINE void rt_imul8(CPU* c, uint32_t s)  { int32_t p = (int32_t)(int8_t)c->r[0] * (int32_t)(int8_t)s; c->r[0] = (c->r[0] & 0xffff0000u) | ((uint32_t)p & 0xffffu); rt_set_cfof(c, p != (int32_t)(int8_t)p, (uint32_t)p, 8); }
RT_INLINE void rt_div32(CPU* c, uint32_t s)  { if (!s) rt_div_fault(c); uint64_t n = ((uint64_t)c->r[2] << 32) | c->r[0], q = n / s; if (q >> 32) rt_div_fault(c); c->r[0] = (uint32_t)q; c->r[2] = (uint32_t)(n % s); }
RT_INLINE void rt_idiv32(CPU* c, uint32_t s) { int64_t n = (int64_t)(((uint64_t)c->r[2] << 32) | c->r[0]), d = (int32_t)s; if (!d) rt_div_fault(c); if (n == INT64_MIN && d == -1) rt_div_fault(c); int64_t q = n / d; if (q != (int64_t)(int32_t)q) rt_div_fault(c); c->r[0] = (uint32_t)q; c->r[2] = (uint32_t)(n % d); }
RT_INLINE void rt_div16(CPU* c, uint32_t s)  { s &= 0xffffu; if (!s) rt_div_fault(c); uint32_t n = ((c->r[2] & 0xffffu) << 16) | (c->r[0] & 0xffffu), q = n / s; if (q >> 16) rt_div_fault(c); c->r[0] = (c->r[0] & 0xffff0000u) | q; c->r[2] = (c->r[2] & 0xffff0000u) | (n % s); }
RT_INLINE void rt_idiv16(CPU* c, uint32_t s) { int32_t n = (int32_t)(((c->r[2] & 0xffffu) << 16) | (c->r[0] & 0xffffu)), d = (int16_t)s; if (!d) rt_div_fault(c); int32_t q = n / d; if (q != (int16_t)q) rt_div_fault(c); c->r[0] = (c->r[0] & 0xffff0000u) | ((uint32_t)q & 0xffffu); c->r[2] = (c->r[2] & 0xffff0000u) | ((uint32_t)(n % d) & 0xffffu); }
RT_INLINE void rt_div8(CPU* c, uint32_t s)   { s &= 0xffu; if (!s) rt_div_fault(c); uint32_t n = c->r[0] & 0xffffu, q = n / s; if (q >> 8) rt_div_fault(c); c->r[0] = (c->r[0] & 0xffff0000u) | ((n % s) << 8) | q; }
RT_INLINE void rt_idiv8(CPU* c, uint32_t s)  { int32_t n = (int16_t)c->r[0], d = (int8_t)s; if (!d) rt_div_fault(c); int32_t q = n / d; if (q != (int8_t)q) rt_div_fault(c); c->r[0] = (c->r[0] & 0xffff0000u) | (((uint32_t)(n % d) & 0xffu) << 8) | ((uint32_t)q & 0xffu); }

/* ---- string instructions. rep: 0 none, 1 rep/repe, 2 repne ---- */
RT_INLINE int32_t rt_step(CPU* c, uint32_t sz) { return c->df ? -(int32_t)(sz / 8) : (int32_t)(sz / 8); }
RT_INLINE uint32_t rt_ld(uint32_t a, uint32_t sz) { return sz == 32 ? LD32(a) : (sz == 16 ? LD16(a) : LD8(a)); }
RT_INLINE void rt_st(uint32_t a, uint32_t v, uint32_t sz) { if (sz == 32) ST32(a, v); else if (sz == 16) ST16(a, v); else ST8(a, v); }
RT_INLINE void rt_movs(CPU* c, uint32_t sz, uint32_t rep)
{
    int32_t d = rt_step(c, sz); uint32_t n = rep ? c->r[1] : 1;
    while (n--) { rt_st(c->r[7], rt_ld(c->r[6], sz), sz); c->r[6] += (uint32_t)d; c->r[7] += (uint32_t)d; }
    if (rep) c->r[1] = 0;
}
RT_INLINE void rt_stos(CPU* c, uint32_t sz, uint32_t rep)
{
    int32_t d = rt_step(c, sz); uint32_t n = rep ? c->r[1] : 1, v = c->r[0];
    while (n--) { rt_st(c->r[7], v, sz); c->r[7] += (uint32_t)d; }
    if (rep) c->r[1] = 0;
}
RT_INLINE void rt_lods(CPU* c, uint32_t sz, uint32_t rep)
{
    int32_t d = rt_step(c, sz); uint32_t n = rep ? c->r[1] : 1;
    while (n--) {
        uint32_t v = rt_ld(c->r[6], sz);
        if (sz == 32) c->r[0] = v; else if (sz == 16) c->r[0] = (c->r[0] & 0xffff0000u) | v; else c->r[0] = (c->r[0] & 0xffffff00u) | v;
        c->r[6] += (uint32_t)d;
    }
    if (rep) c->r[1] = 0;
}
RT_INLINE void rt_cmp_flags(CPU* c, uint32_t a, uint32_t b, uint32_t sz)
{
    uint32_t m = rt_mask(sz);
    c->cc_kind = CC_SUB; c->cc_sz = sz; c->cc_a = a & m; c->cc_b = b & m; c->cc_res = (a - b) & m; c->cc_cf = 0;
}
RT_INLINE void rt_scas(CPU* c, uint32_t sz, uint32_t rep)
{
    int32_t d = rt_step(c, sz); uint32_t m = rt_mask(sz), acc = c->r[0] & m;
    for (;;) {
        if (rep && c->r[1] == 0) break;
        uint32_t v = rt_ld(c->r[7], sz); c->r[7] += (uint32_t)d;
        rt_cmp_flags(c, acc, v, sz);
        if (!rep) break;
        c->r[1]--;
        uint32_t zf = (acc == v);
        if (rep == 1 ? !zf : zf) break;
    }
}
RT_INLINE void rt_cmps(CPU* c, uint32_t sz, uint32_t rep)
{
    int32_t d = rt_step(c, sz);
    for (;;) {
        if (rep && c->r[1] == 0) break;
        uint32_t a = rt_ld(c->r[6], sz), b = rt_ld(c->r[7], sz);
        c->r[6] += (uint32_t)d; c->r[7] += (uint32_t)d;
        rt_cmp_flags(c, a, b, sz);
        if (!rep) break;
        c->r[1]--;
        uint32_t zf = (a == b);
        if (rep == 1 ? !zf : zf) break;
    }
}

/* ============================ integer stragglers ============================ */
RT_INLINE void rt_sahf(CPU* c) { uint32_t ah = (c->r[0] >> 8) & 0xffu; rt_set_eflags(c, (CPU_EFLAGS(c) & EF_OF) | (ah & (EF_CF | EF_PF | EF_AF | EF_ZF | EF_SF))); }
RT_INLINE uint32_t rt_rcl(CPU* c, uint32_t v, uint32_t cnt, uint32_t n)
{
    uint32_t m = rt_mask(n); v &= m; cnt = (cnt & 31u) % (n + 1u); if (!cnt) return v;
    uint32_t cf = CPU_CF(c);
    for (uint32_t i = 0; i < cnt; ++i) { uint32_t nc = (v >> (n - 1)) & 1u; v = ((v << 1) | cf) & m; cf = nc; }
    uint32_t of = ((v >> (n - 1)) & 1u) ^ cf;
    rt_set_eflags(c, (CPU_EFLAGS(c) & ~(EF_CF | EF_OF)) | cf | (of << 11));
    return v;
}
RT_INLINE uint32_t rt_rcr(CPU* c, uint32_t v, uint32_t cnt, uint32_t n)
{
    uint32_t m = rt_mask(n); v &= m; cnt = (cnt & 31u) % (n + 1u); if (!cnt) return v;
    uint32_t cf = CPU_CF(c);
    for (uint32_t i = 0; i < cnt; ++i) { uint32_t nc = v & 1u; v = (v >> 1) | (cf << (n - 1)); cf = nc; }
    uint32_t of = ((v >> (n - 1)) & 1u) ^ ((v >> (n - 2)) & 1u);
    rt_set_eflags(c, (CPU_EFLAGS(c) & ~(EF_CF | EF_OF)) | cf | (of << 11));
    return v;
}

/* ================================== x87 =====================================
 * Registers are doubles (53-bit mantissa). The control word is tracked: when its precision field is 24-bit,
 * arithmetic results are rounded to float (double rounding is innocuous for + - * / sqrt). */
#define FST(c, i) ((c)->fp[((c)->top + (uint32_t)(i)) & 7u])
RT_INLINE void rt_fpush(CPU* c, double v) { c->top = (c->top - 1u) & 7u; c->fp[c->top] = v; }
RT_INLINE void rt_fpop(CPU* c) { c->top = (c->top + 1u) & 7u; }
RT_INLINE double rt_fround(const CPU* c, double v) { return ((c->fcw >> 8) & 3u) == 0 ? (double)(float)v : v; }
RT_INLINE double rt_ldf(uint32_t a) { float f; memcpy(&f, g_mem + a, 4); return (double)f; }
RT_INLINE double rt_ldd(uint32_t a) { double d; memcpy(&d, g_mem + a, 8); return d; }
RT_INLINE void rt_stf(uint32_t a, double v) { float f = (float)v; memcpy(g_mem + a, &f, 4); }
RT_INLINE void rt_std(uint32_t a, double v) { memcpy(g_mem + a, &v, 8); }

RT_INLINE double rt_ldt(uint32_t a)   /* 80-bit extended -> double */
{
    uint64_t m; uint16_t se; memcpy(&m, g_mem + a, 8); memcpy(&se, g_mem + a + 8, 2);
    int e = se & 0x7fff; double r;
    if (e == 0 && m == 0) r = 0.0;
    else if (e == 0x7fff) r = ((m << 1) == 0) ? (double)INFINITY : (double)NAN;
    else r = ldexp((double)m, e - 16383 - 63);
    return (se & 0x8000) ? -r : r;
}
RT_INLINE void rt_stt(uint32_t a, double v)   /* double -> 80-bit extended */
{
    uint64_t m = 0; uint16_t se = 0;
    if (v != v) { se = 0x7fff; m = 0xC000000000000000ull; }
    else if (isinf(v)) { se = 0x7fff; m = 0x8000000000000000ull; }
    else if (v != 0.0) { int e; double f = frexp(fabs(v), &e); m = (uint64_t)ldexp(f, 64); se = (uint16_t)(e - 1 + 16383); }
    if (signbit(v)) se |= 0x8000;
    memcpy(g_mem + a, &m, 8); memcpy(g_mem + a + 8, &se, 2);
}

/* compares: C0=0x100 C1=0x200 C2=0x400 C3=0x4000 */
RT_INLINE void rt_fcom(CPU* c, double a, double b)
{
    uint32_t cc = (a != a || b != b) ? 0x4500u : (a > b ? 0u : (a < b ? 0x100u : 0x4000u));
    c->fsw = (c->fsw & ~0x4700u) | cc;
}
RT_INLINE void rt_fcomi(CPU* c, double a, double b)
{
    rt_set_eflags(c, (a != a || b != b) ? (EF_ZF | EF_PF | EF_CF) : (a > b ? 0u : (a < b ? EF_CF : EF_ZF)));
}
RT_INLINE uint32_t rt_fnstsw(const CPU* c) { return (c->fsw & ~0x3800u) | (c->top << 11); }
RT_INLINE uint32_t rt_fnstsw_t(const CPU* c, uint32_t top) { return (c->fsw & ~0x3800u) | (top << 11); }
extern uint32_t rt_fcw24;                        /* rt.c: times the control word was loaded with 24-bit precision */
RT_INLINE void rt_fldcw(CPU* c, uint32_t v) { c->fcw = v; if (!(v & 0x300u)) rt_fcw24++; }
RT_INLINE void rt_fxam(CPU* c, double v)
{
    uint32_t cc;
    switch (fpclassify(v)) { case FP_NAN: cc = 0x100; break; case FP_INFINITE: cc = 0x500; break; case FP_ZERO: cc = 0x4000; break;
                             case FP_SUBNORMAL: cc = 0x4400; break; default: cc = 0x400; break; }
    c->fsw = (c->fsw & ~0x4700u) | cc | (signbit(v) ? 0x200u : 0u);
}

/* float -> integer honouring the rounding-control field; out of range / NaN gives the "integer indefinite" value */
RT_INLINE double rt_round_rc(const CPU* c, double v)
{
    switch ((c->fcw >> 10) & 3u) { case 0: return nearbyint(v); case 1: return floor(v); case 2: return ceil(v); default: return trunc(v); }
}
RT_INLINE uint32_t rt_fist32(const CPU* c, double v) { double r = rt_round_rc(c, v); return (r >= -2147483648.0 && r <= 2147483647.0) ? (uint32_t)(int32_t)r : 0x80000000u; }
RT_INLINE uint32_t rt_fist16(const CPU* c, double v) { double r = rt_round_rc(c, v); return (r >= -32768.0 && r <= 32767.0) ? ((uint32_t)(int32_t)r & 0xffffu) : 0x8000u; }
RT_INLINE uint64_t rt_fist64(const CPU* c, double v) { double r = rt_round_rc(c, v); return (r >= -9223372036854775808.0 && r < 9223372036854775808.0) ? (uint64_t)(int64_t)r : 0x8000000000000000ull; }

/* transcendental / special operations on ST(0), ST(1) */
RT_INLINE void rt_fsqrt(CPU* c)   { FST(c, 0) = rt_fround(c, sqrt(FST(c, 0))); }
RT_INLINE void rt_frndint(CPU* c) { FST(c, 0) = rt_round_rc(c, FST(c, 0)); }
RT_INLINE void rt_fsin(CPU* c)    { FST(c, 0) = sin(FST(c, 0)); c->fsw &= ~0x400u; }
RT_INLINE void rt_fcos(CPU* c)    { FST(c, 0) = cos(FST(c, 0)); c->fsw &= ~0x400u; }
RT_INLINE void rt_fsincos(CPU* c) { double x = FST(c, 0); FST(c, 0) = sin(x); rt_fpush(c, cos(x)); c->fsw &= ~0x400u; }
RT_INLINE void rt_fptan(CPU* c)   { FST(c, 0) = tan(FST(c, 0)); rt_fpush(c, 1.0); c->fsw &= ~0x400u; }
RT_INLINE void rt_fpatan(CPU* c)  { FST(c, 1) = atan2(FST(c, 1), FST(c, 0)); rt_fpop(c); }
RT_INLINE void rt_f2xm1(CPU* c)   { FST(c, 0) = expm1(FST(c, 0) * 0.6931471805599453); }
RT_INLINE void rt_fyl2x(CPU* c)   { FST(c, 1) = FST(c, 1) * log2(FST(c, 0)); rt_fpop(c); }
RT_INLINE void rt_fyl2xp1(CPU* c) { FST(c, 1) = FST(c, 1) * log2(FST(c, 0) + 1.0); rt_fpop(c); }
RT_INLINE void rt_fscale(CPU* c)  { double s = trunc(FST(c, 1)); if (s > 100000.0) s = 100000.0; if (s < -100000.0) s = -100000.0; FST(c, 0) = ldexp(FST(c, 0), (int)s); }
RT_INLINE void rt_fxtract(CPU* c) { int e; double f = frexp(FST(c, 0), &e); FST(c, 0) = (double)(e - 1); rt_fpush(c, f * 2.0); }
RT_INLINE void rt_fprem_g(CPU* c, int ieee)
{
    double a = FST(c, 0), b = FST(c, 1), r = ieee ? remainder(a, b) : fmod(a, b), qd = ieee ? nearbyint(a / b) : trunc(a / b);
    if (!(fabs(qd) < 1e18)) qd = 0.0;
    uint32_t q = (uint32_t)((uint64_t)fabs(qd) & 7u);
    FST(c, 0) = r;
    c->fsw = (c->fsw & ~0x4700u) | ((q & 4u) ? 0x100u : 0u) | ((q & 1u) ? 0x200u : 0u) | ((q & 2u) ? 0x4000u : 0u);
}
RT_INLINE void rt_fprem(CPU* c)  { rt_fprem_g(c, 0); }
RT_INLINE void rt_fprem1(CPU* c) { rt_fprem_g(c, 1); }
RT_INLINE void rt_fnstenv(CPU* c, uint32_t a)   /* 32-bit protected-mode environment image (28 bytes); tag word is not tracked */
{
    ST32(a, c->fcw & 0xffffu); ST32(a + 4, rt_fnstsw(c)); ST32(a + 8, 0xffffu);
    ST32(a + 12, 0); ST32(a + 16, 0); ST32(a + 20, 0); ST32(a + 24, 0);
    c->fcw |= 0x3fu;                                  /* FNSTENV masks all exceptions */
}
RT_INLINE void rt_fldenv(CPU* c, uint32_t a)
{
    c->fcw = LD32(a) & 0xffffu; uint32_t sw = LD32(a + 4) & 0xffffu; c->top = (sw >> 11) & 7u; c->fsw = sw & ~0x3800u;
}
RT_INLINE void rt_fninit(CPU* c) { c->fcw = 0x37Fu; c->fsw = 0; c->top = 0; }
RT_INLINE void rt_fnsave(CPU* c, uint32_t a)   /* 108-byte image: environment + ST0..ST7 as 80-bit, then FNINIT */
{
    uint32_t cw = c->fcw; rt_fnstenv(c, a); c->fcw = cw;
    for (int i = 0; i < 8; i++) rt_stt(a + 28 + 10u * (uint32_t)i, FST(c, i));
    rt_fninit(c);
}
RT_INLINE void rt_frstor(CPU* c, uint32_t a)
{
    rt_fldenv(c, a);
    for (int i = 0; i < 8; i++) FST(c, i) = rt_ldt(a + 28 + 10u * (uint32_t)i);
}

#endif
