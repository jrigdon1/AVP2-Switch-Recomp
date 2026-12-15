#define _GNU_SOURCE 1
// Host implementations of Win32 imports (first slice: what the VC6 C runtime needs at startup, plus common extras).
// Calling convention: arguments are read from the guest stack with IARG(c, i); the return value is the C return value.
// `pop` in the table is the number of argument bytes a stdcall callee removes.
#include "rt.h"
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

uint32_t rt_last_error;
#define g_last_error rt_last_error
static uint32_t g_next_heap = 0x00070000u;
static uint32_t g_tls_used;                               /* bitmask of allocated TLS slots (64 max, two words) */
static uint32_t g_tls_used_hi;
#define TLS_ARRAY (c->fs_base + 0xE10u)            /* per guest thread (rt_thread.c gives each its own TIB) */

static uint32_t gstrlen(uint32_t a) { uint32_t n = 0; while (LD8(a + n)) ++n; return n; }

/* ---------------- process / module information ---------------- */
#define IMP(name) static uint32_t imp_##name(CPU* c)
#define UNUSED (void)c

IMP(GetVersion) { UNUSED; return 0x0A280105u; }            /* Windows XP: 5.1, build 2600 */
IMP(GetVersionExA)
{
    uint32_t p = IARG(c, 0);
    memset(g_mem + p + 4, 0, LD32(p) > 20 ? LD32(p) - 4 : 16);
    ST32(p + 4, 5); ST32(p + 8, 1); ST32(p + 12, 2600); ST32(p + 16, 2);
    return 1;
}
static const char* g_cmdline = "lithtech.exe";
void rt_set_command_line(const char* s) { g_cmdline = s; }
IMP(GetCommandLineA) { UNUSED; static uint32_t s; if (!s) s = rt_new_cstring(g_cmdline); return s; }
IMP(GetStartupInfoA) { uint32_t p = IARG(c, 0); memset(g_mem + p, 0, 68); ST32(p, 68); return 0; }
IMP(GetModuleHandleA)
{
    uint32_t n = IARG(c, 0);
    if (!n) return rt_image_base();
    char buf[64]; uint32_t i = 0; for (; i < 63 && LD8(n + i); ++i) buf[i] = (char)LD8(n + i); buf[i] = 0;
    if (!strcmp(buf, "lithtech.exe") || !strcmp(buf, "LithTech.exe")) return rt_image_base();
    return 0;
}
IMP(GetModuleFileNameA)
{
    const char* path = "C:\\avp2\\lithtech.exe"; uint32_t buf = IARG(c, 1), sz = IARG(c, 2), n = (uint32_t)strlen(path);
    if (sz == 0) return 0;
    if (n >= sz) n = sz - 1;
    memcpy(g_mem + buf, path, n); ST8(buf + n, 0);
    return n;
}
IMP(GetCurrentProcess) { UNUSED; return 0xffffffffu; }
IMP(GetLastError) { UNUSED; return g_last_error; }
IMP(SetLastError) { g_last_error = IARG(c, 0); return 0; }
IMP(GetStdHandle) { uint32_t n = IARG(c, 0); return n == 0xfffffff6u ? 1 : n == 0xfffffff5u ? 2 : n == 0xfffffff4u ? 3 : 0xffffffffu; }
IMP(SetHandleCount) { return IARG(c, 0); }
IMP(GetFileType) { uint32_t h = IARG(c, 0); return (h >= 1 && h <= 3) ? 2u : 0u; }   /* FILE_TYPE_CHAR for the std handles */
IMP(CloseHandle) { UNUSED; return 1; }
IMP(WriteFile)
{
    uint32_t h = IARG(c, 0), buf = IARG(c, 1), n = IARG(c, 2), pw = IARG(c, 3);
    if (h == 2 || h == 3) { fwrite(g_mem + buf, 1, n, h == 2 ? stdout : stderr); if (pw) ST32(pw, n); return 1; }
    g_last_error = 6; return 0;                               /* ERROR_INVALID_HANDLE until file I/O is implemented */
}
IMP(ExitProcess) { fprintf(stderr, "[ExitProcess(%u)]\n", IARG(c, 0)); rt_backtrace(c); fflush(stdout); fflush(stderr); exit((int)IARG(c, 0)); return 0; }
IMP(TerminateProcess) { fflush(stdout); fflush(stderr); exit((int)IARG(c, 1)); return 0; }
IMP(GetEnvironmentStrings) { UNUSED; return RT_STRINGS + 0x800u; }   /* empty block: two terminators (zeroed memory) */
IMP(FreeEnvironmentStrings) { UNUSED; return 1; }
IMP(GetACP) { UNUSED; return 1252; }
IMP(GetOEMCP) { UNUSED; return 437; }
IMP(GetCPInfo) { uint32_t p = IARG(c, 1); memset(g_mem + p, 0, 18); ST32(p, 1); ST8(p + 4, '?'); return 1; }
IMP(SetUnhandledExceptionFilter) { UNUSED; return 0; }
IMP(UnhandledExceptionFilter) { UNUSED; return 1; }
IMP(RaiseException) { fprintf(stderr, "\nguest called RaiseException(code=0x%08x)\n", IARG(c, 0)); abort(); return 0; }
IMP(RtlUnwind) { UNUSED; fprintf(stderr, "\nguest called RtlUnwind (C++/SEH unwinding is not implemented)\n"); abort(); return 0; }

/* ---------------- memory ---------------- */
IMP(GetProcessHeap) { UNUSED; return 0x00070000u; }
IMP(HeapCreate) { UNUSED; return g_next_heap += 0x1000u; }
IMP(HeapDestroy) { UNUSED; return 1; }
IMP(HeapAlloc)
{
    uint32_t flags = IARG(c, 1), n = IARG(c, 2), p = rt_malloc(n);
    if (p && (flags & 8u)) memset(g_mem + p, 0, n);
    return p;
}
IMP(HeapFree) { rt_free(IARG(c, 2)); return 1; }
IMP(HeapReAlloc)
{
    uint32_t flags = IARG(c, 1), old = IARG(c, 2), n = IARG(c, 3);
    if (!old) return 0;
    uint32_t osz = rt_msize(old), p = rt_malloc(n);
    if (!p) return 0;
    uint32_t keep = osz < n ? osz : n;
    memcpy(g_mem + p, g_mem + old, keep);
    if ((flags & 8u) && n > keep) memset(g_mem + p + keep, 0, n - keep);
    rt_free(old);
    return p;
}
IMP(HeapSize) { return rt_msize(IARG(c, 2)); }
IMP(HeapCompact) { UNUSED; return 0; }
IMP(VirtualAlloc) { uint32_t addr = IARG(c, 0), n = IARG(c, 1); return addr ? addr : rt_valloc(n); }
IMP(VirtualFree) { if (IARG(c, 2) & 0x8000u) rt_vfree(IARG(c, 0)); return 1; }          /* MEM_RELEASE; decommitted pages just stay */
IMP(VirtualQuery)
{
    uint32_t a = IARG(c, 0), p = IARG(c, 1);
    memset(g_mem + p, 0, 28);
    ST32(p, a & ~0xfffu); ST32(p + 4, a & ~0xfffu); ST32(p + 8, 4); ST32(p + 12, 0x1000); ST32(p + 16, 0x1000); ST32(p + 20, 4); ST32(p + 24, 0x20000);
    return 28;
}
IMP(IsBadReadPtr) { uint32_t p = IARG(c, 0), n = IARG(c, 1); return (p < 0x1000u || (uint64_t)p + n > RT_GUEST_SIZE) ? 1u : 0u; }
IMP(IsBadCodePtr) { uint32_t p = IARG(c, 0); return (p < 0x1000u || p >= RT_GUEST_SIZE) ? 1u : 0u; }
IMP(GetSystemInfo)
{
    uint32_t p = IARG(c, 0); memset(g_mem + p, 0, 36);
    ST32(p + 4, 4096); ST32(p + 8, 0x10000); ST32(p + 12, 0x7ffeffffu); ST32(p + 16, 1); ST32(p + 20, 1); ST32(p + 24, 586); ST32(p + 28, 0x10000); ST16(p + 32, 6);
    return 0;
}
IMP(GlobalMemoryStatus)
{
    uint32_t p = IARG(c, 0); memset(g_mem + p, 0, 32);
    ST32(p, 32); ST32(p + 4, 10); ST32(p + 8, 512u << 20); ST32(p + 12, 256u << 20); ST32(p + 16, 1024u << 20); ST32(p + 20, 768u << 20); ST32(p + 24, 0x7ffe0000u); ST32(p + 28, 0x70000000u);
    return 0;
}

/* ---------------- thread-local storage (slots live in guest memory at TIB+0xE10, like Windows) ---------------- */
IMP(TlsAlloc)
{
    UNUSED;
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t* w = i < 32 ? &g_tls_used : &g_tls_used_hi; uint32_t bit = 1u << (i & 31);
        if (!(*w & bit)) { *w |= bit; rt_thread_tls_clear(i); return i; }
    }
    return 0xffffffffu;
}
IMP(TlsFree) { uint32_t i = IARG(c, 0); if (i < 64) { (i < 32 ? &g_tls_used : &g_tls_used_hi)[0] &= ~(1u << (i & 31)); return 1; } return 0; }
IMP(TlsGetValue) { uint32_t i = IARG(c, 0); g_last_error = 0; return i < 64 ? LD32(TLS_ARRAY + 4 * i) : 0; }
IMP(TlsSetValue) { uint32_t i = IARG(c, 0); if (i >= 64) return 0; ST32(TLS_ARRAY + 4 * i, IARG(c, 1)); return 1; }

/* ---------------- interlocked operations (guest threads are cooperative: rt_thread.c) ---------------- */
IMP(InterlockedIncrement) { uint32_t p = IARG(c, 0), v = LD32(p) + 1; ST32(p, v); return v; }
IMP(InterlockedDecrement) { uint32_t p = IARG(c, 0), v = LD32(p) - 1; ST32(p, v); return v; }
IMP(InterlockedExchange) { uint32_t p = IARG(c, 0), old = LD32(p); ST32(p, IARG(c, 1)); return old; }

/* ---------------- time ---------------- */
IMP(QueryPerformanceFrequency) { uint32_t p = IARG(c, 0); ST32(p, 1000000u); ST32(p + 4, 0); return 1; }
IMP(QueryPerformanceCounter) { uint32_t p = IARG(c, 0); uint64_t t = rt_now_us(); ST32(p, (uint32_t)t); ST32(p + 4, (uint32_t)(t >> 32)); return 1; }
IMP(GetTickCount) { UNUSED; return (uint32_t)(rt_now_us() / 1000u) + 60000u; }
IMP(GetSystemTimeAsFileTime)
{
    uint32_t p = IARG(c, 0); uint64_t t = rt_wall_us() * 10u + 116444736000000000ull;
    ST32(p, (uint32_t)t); ST32(p + 4, (uint32_t)(t >> 32)); return 0;
}

/* ---------------- strings / code pages ---------------- */
IMP(lstrlenA) { return gstrlen(IARG(c, 0)); }
IMP(lstrcpyA) { uint32_t d = IARG(c, 0), s = IARG(c, 1), n = gstrlen(s) + 1; memmove(g_mem + d, g_mem + s, n); return d; }

IMP(WideCharToMultiByte)      /* (cp, flags, wstr, wlen, mb, mblen, defchar, usedef): non-ASCII becomes '?' */
{
    uint32_t w = IARG(c, 2), wl = IARG(c, 3), mb = IARG(c, 4), ml = IARG(c, 5);
    if (wl == 0xffffffffu) { wl = 0; while (LD16(w + 2 * wl)) ++wl; ++wl; }
    if (ml == 0) return wl;
    uint32_t n = wl < ml ? wl : ml;
    for (uint32_t i = 0; i < n; ++i) { uint32_t u = LD16(w + 2 * i); ST8(mb + i, u < 0x100 ? u : '?'); }
    if (n < wl) { g_last_error = 122; return 0; }
    return n;
}
IMP(MultiByteToWideChar)      /* (cp, flags, mb, mblen, wstr, wlen) */
{
    uint32_t mb = IARG(c, 2), ml = IARG(c, 3), w = IARG(c, 4), wl = IARG(c, 5);
    if (ml == 0xffffffffu) ml = gstrlen(mb) + 1;
    if (wl == 0) return ml;
    uint32_t n = ml < wl ? ml : wl;
    for (uint32_t i = 0; i < n; ++i) ST16(w + 2 * i, LD8(mb + i));
    if (n < ml) { g_last_error = 122; return 0; }
    return n;
}
static uint32_t lcmap(uint32_t flags, uint32_t src, uint32_t n, uint32_t dst, uint32_t dn, int wide)
{
    uint32_t sz = wide ? 2u : 1u;
    if (n == 0xffffffffu) { n = 0; while ((wide ? LD16(src + 2 * n) : LD8(src + n))) ++n; ++n; }
    if (dn == 0) return n;
    if (n > dn) { g_last_error = 122; return 0; }
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t ch = wide ? LD16(src + 2 * i) : LD8(src + i);
        if ((flags & 0x200u) && ch >= 'a' && ch <= 'z') ch -= 32;
        else if ((flags & 0x100u) && ch >= 'A' && ch <= 'Z') ch += 32;
        if (wide) ST16(dst + 2 * i, ch); else ST8(dst + i, ch);
    }
    (void)sz;
    return n;
}
IMP(LCMapStringA) { return lcmap(IARG(c, 1), IARG(c, 2), IARG(c, 3), IARG(c, 4), IARG(c, 5), 0); }
IMP(LCMapStringW) { return lcmap(IARG(c, 1), IARG(c, 2), IARG(c, 3), IARG(c, 4), IARG(c, 5), 1); }
static uint32_t ctype1(uint32_t ch)
{
    uint32_t t = 0;
    if (ch >= 'A' && ch <= 'Z') t |= 0x101;                     /* C1_UPPER | C1_ALPHA */
    if (ch >= 'a' && ch <= 'z') t |= 0x102;                     /* C1_LOWER | C1_ALPHA */
    if (ch >= '0' && ch <= '9') t |= 0x084;                     /* C1_DIGIT | C1_XDIGIT */
    if ((ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) t |= 0x080;
    if (ch == ' ' || (ch >= 9 && ch <= 13)) t |= 0x008;         /* C1_SPACE */
    if (ch == ' ' || ch == 9) t |= 0x040;                       /* C1_BLANK */
    if (ch < 32 || ch == 127) t |= 0x020;                       /* C1_CNTRL */
    if (ch > 32 && ch < 127 && !((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))) t |= 0x010;   /* C1_PUNCT */
    return t;
}
static uint32_t stringtype(uint32_t src, uint32_t n, uint32_t out, int wide)
{
    if (n == 0xffffffffu) { n = 0; while ((wide ? LD16(src + 2 * n) : LD8(src + n))) ++n; ++n; }
    for (uint32_t i = 0; i < n; ++i) ST16(out + 2 * i, ctype1(wide ? LD16(src + 2 * i) : LD8(src + i)));
    return 1;
}
IMP(GetStringTypeA) { return stringtype(IARG(c, 2), IARG(c, 3), IARG(c, 4), 0); }
IMP(GetStringTypeW) { return stringtype(IARG(c, 1), IARG(c, 2), IARG(c, 3), 1); }

/* ---------------- winmm ---------------- */
IMP(timeGetTime) { UNUSED; return (uint32_t)(rt_now_us() / 1000u) + 60000u; }

#define E(dll, name, pop) { dll, #name, imp_##name, pop }
#define EA(dll, name, impl, pop) { dll, name, imp_##impl, pop }
const RtImpImpl rt_impls[] = {
    E("KERNEL32.dll", GetVersion, 0), E("KERNEL32.dll", GetVersionExA, 4), E("KERNEL32.dll", GetCommandLineA, 0),
    E("KERNEL32.dll", GetStartupInfoA, 4), E("KERNEL32.dll", GetModuleHandleA, 4), E("KERNEL32.dll", GetModuleFileNameA, 12),
    E("KERNEL32.dll", GetCurrentProcess, 0), E("KERNEL32.dll", GetLastError, 0),
    E("KERNEL32.dll", SetLastError, 4), E("KERNEL32.dll", GetStdHandle, 4), E("KERNEL32.dll", SetHandleCount, 4),
    E("KERNEL32.dll", GetFileType, 4), E("KERNEL32.dll", CloseHandle, 4), E("KERNEL32.dll", WriteFile, 20),
    E("KERNEL32.dll", ExitProcess, 4), E("KERNEL32.dll", TerminateProcess, 8),
    E("KERNEL32.dll", GetEnvironmentStrings, 0), EA("KERNEL32.dll", "GetEnvironmentStringsW", GetEnvironmentStrings, 0),
    EA("KERNEL32.dll", "FreeEnvironmentStringsA", FreeEnvironmentStrings, 4), EA("KERNEL32.dll", "FreeEnvironmentStringsW", FreeEnvironmentStrings, 4),
    E("KERNEL32.dll", GetACP, 0), E("KERNEL32.dll", GetOEMCP, 0), E("KERNEL32.dll", GetCPInfo, 8),
    E("KERNEL32.dll", SetUnhandledExceptionFilter, 4), E("KERNEL32.dll", UnhandledExceptionFilter, 4),
    E("KERNEL32.dll", RaiseException, 16), E("KERNEL32.dll", RtlUnwind, 16),
    E("KERNEL32.dll", GetProcessHeap, 0), E("KERNEL32.dll", HeapCreate, 12), E("KERNEL32.dll", HeapDestroy, 4),
    E("KERNEL32.dll", HeapAlloc, 12), E("KERNEL32.dll", HeapFree, 12), E("KERNEL32.dll", HeapReAlloc, 16),
    E("KERNEL32.dll", HeapSize, 12), E("KERNEL32.dll", HeapCompact, 8),
    E("KERNEL32.dll", VirtualAlloc, 16), E("KERNEL32.dll", VirtualFree, 12), E("KERNEL32.dll", VirtualQuery, 12),
    E("KERNEL32.dll", IsBadReadPtr, 8), EA("KERNEL32.dll", "IsBadWritePtr", IsBadReadPtr, 8), E("KERNEL32.dll", IsBadCodePtr, 4),
    E("KERNEL32.dll", GetSystemInfo, 4), E("KERNEL32.dll", GlobalMemoryStatus, 4),
    E("KERNEL32.dll", TlsAlloc, 0), E("KERNEL32.dll", TlsFree, 4), E("KERNEL32.dll", TlsGetValue, 4), E("KERNEL32.dll", TlsSetValue, 8),
    E("KERNEL32.dll", InterlockedIncrement, 4), E("KERNEL32.dll", InterlockedDecrement, 4), E("KERNEL32.dll", InterlockedExchange, 8),
    E("KERNEL32.dll", QueryPerformanceFrequency, 4), E("KERNEL32.dll", QueryPerformanceCounter, 4),
    E("KERNEL32.dll", GetTickCount, 0), E("KERNEL32.dll", GetSystemTimeAsFileTime, 4),
    E("KERNEL32.dll", lstrlenA, 4), E("KERNEL32.dll", lstrcpyA, 8),
    E("KERNEL32.dll", WideCharToMultiByte, 32), E("KERNEL32.dll", MultiByteToWideChar, 24),
    E("KERNEL32.dll", LCMapStringA, 24), E("KERNEL32.dll", LCMapStringW, 24),
    E("KERNEL32.dll", GetStringTypeA, 20), E("KERNEL32.dll", GetStringTypeW, 16),
    E("WINMM.dll", timeGetTime, 0),
};
const uint32_t rt_nimpls = sizeof rt_impls / sizeof rt_impls[0];
