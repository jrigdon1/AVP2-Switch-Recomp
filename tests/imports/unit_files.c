// Files that live in memory while they are open (rt_files.c, mf_*) against the C library: random reads, writes, seeks, truncation, flushes and
// reopening in every CreateFile mode; contents on disk compared after every close. Also: recovery of "<name>.sav.new", no leftovers.
// Build: gcc -std=gnu11 -O1 -w -Iruntime -o unit_files tests/imports/unit_files.c runtime/rt*.c -lm -lgdi32 -luser32 -lwinmm
// Run:   ./unit_files <empty scratch dir> [operations]
#include "rt.h"
#include "rt_host.h"
#include <stdarg.h>

/* the runtime expects these tables from lifted code: one fake guest function stands in for a window procedure */
static void fake_wndproc(CPU* c) { c->r[0] = IARG(c, 1) + IARG(c, 2) * 2u; c->r[4] += 4u + 16u; }   /* stdcall, 4 args */
#define FAKE_PROC 0x00401000u
const RtFunc rt_funcs[] = { { FAKE_PROC, fake_wndproc } };
const uint32_t rt_nfuncs = 1;
const RtFuncName rt_func_names[] = { { FAKE_PROC, "fake_wndproc" } };
const uint32_t rt_nfunc_names = 1;
const RtImport rt_imports[] = { { 0, "x", "x" } };
const uint32_t rt_nimports = 0;

static CPU cpu;
static int bad;
static RtImpFn find(const char* dll, const char* name, uint32_t* pop)
{
    const RtImplTable t[] = { { rt_impls_thread, &rt_nimpls_thread }, { rt_impls_files, &rt_nimpls_files }, { rt_impls_win, &rt_nimpls_win }, { rt_impls, &rt_nimpls } };
    for (int k = 0; k < 4; ++k) for (uint32_t i = 0; i < *t[k].n; ++i)
        if (!strcasecmp(t[k].t[i].dll, dll) && !strcmp(t[k].t[i].name, name)) { *pop = t[k].t[i].pop; return t[k].t[i].fn; }
    fprintf(stderr, "no implementation for %s!%s\n", dll, name); exit(1);
}
/* call(dll, name, nargs, args...) with the stack laid out like a real call: [esp] = return address, args above */
static uint32_t call(const char* dll, const char* name, int n, ...)
{
    uint32_t pop; RtImpFn fn = find(dll, name, &pop);
    if (pop != 4u * (uint32_t)n && strcmp(name, "wsprintfA")) { printf("  FAIL %s: table pops %u bytes, test passes %d args\n", name, pop, n); ++bad; }
    va_list ap; va_start(ap, n);
    uint32_t esp = cpu.r[4];
    cpu.r[4] -= 4u + 4u * (uint32_t)n; ST32(cpu.r[4], 0xdeadbeefu);
    for (int i = 0; i < n; ++i) ST32(cpu.r[4] + 4u + 4u * (uint32_t)i, va_arg(ap, uint32_t));
    va_end(ap);
    uint32_t r = fn(&cpu);
    cpu.r[4] = esp;
    return r;
}
static uint32_t gs(const char* s) { uint32_t a = rt_malloc((uint32_t)strlen(s) + 1); memcpy(g_mem + a, s, strlen(s) + 1); return a; }
static void check(const char* what, int ok) { printf("  %-46s %s\n", what, ok ? "ok" : "FAIL"); bad += !ok; }
static int gstreq(uint32_t a, const char* s) { return !strcmp((const char*)g_mem + a, s); }
#include <sys/stat.h>
static uint32_t rs = 12345; static uint32_t rnd(uint32_t n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs % n; }
static int same_file(const char* a, const char* b)
{
    FILE* f = fopen(a, "rb"), *g = fopen(b, "rb"); int ok = f && g, x, y;
    while (ok) { x = getc(f); y = getc(g); if (x != y) ok = 0; if (x == EOF) break; }
    if (f) fclose(f); if (g) fclose(g); return ok;
}
int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    int ops = argc > 2 ? atoi(argv[2]) : 200000;
    rt_set_game_root(argv[1]); if (rt_env_init()) return 1;
    rt_cpu_init(&cpu); rt_thread_init(&cpu); rt_bind_imports();
    const char* K = "KERNEL32.dll"; uint32_t N = 70000, buf = rt_malloc(N), wr = rt_malloc(16);
    char mine[600], ref[600], nw[600]; snprintf(mine, 600, "%s/Save/t.sav", argv[1]); snprintf(ref, 600, "%s/ref.bin", argv[1]); snprintf(nw, 600, "%s/Save/t.sav.new", argv[1]);
    remove(mine); remove(nw); remove(ref); fclose(fopen(ref, "wb"));
    uint32_t name = gs("Save\\t.sav"), h = 0; FILE* f = NULL; int writable = 0, diff = 0, opens = 0; uint8_t* tmp = malloc(N);
    static const uint32_t modes[] = { 2, 3, 3, 3, 4, 4, 5 };
    freopen(argc > 3 ? argv[3] : "NUL", "w", stderr);
    for (int i = 0; i < ops && !diff; ++i) {
        if (!h) {
            uint32_t m = opens ? modes[rnd(7)] : 2; writable = m != 3 || rnd(2);
            h = call(K, "CreateFileA", 7, name, writable ? 0xC0000000u : 0x80000000u, 0u, 0u, m, 0x80u, 0u); ++opens;
            if (h == 0xffffffffu) { printf("open failed, mode %u\n", m); ++diff; break; }
            f = fopen(ref, m == 2 || m == 5 ? "w+b" : "r+b"); continue;
        }
        uint32_t k = rnd(100);
        if (k < 30) {
            uint32_t n = rnd(20) ? rnd(300) : rnd(N); memset(tmp, 0, n);
            uint32_t ok = call(K, "ReadFile", 5, h, buf, n, wr, 0u); fseek(f, 0, SEEK_CUR); uint32_t r = (uint32_t)fread(tmp, 1, n, f); fseek(f, 0, SEEK_CUR);
            if (!ok || LD32(wr) != r || memcmp(tmp, g_mem + buf, r)) { printf("op %d: read differs\n", i); ++diff; }
        } else if (k < 65) {
            uint32_t n = rnd(50) ? rnd(900) : rnd(N); for (uint32_t j = 0; j < n; ++j) tmp[j] = (uint8_t)rnd(256); memcpy(g_mem + buf, tmp, n);
            uint32_t ok = call(K, "WriteFile", 5, h, buf, n, wr, 0u);
            if (writable) { fseek(f, 0, SEEK_CUR); fwrite(tmp, 1, n, f); if (!ok || LD32(wr) != n) { printf("op %d: write failed\n", i); ++diff; } }
            else if (ok) { printf("op %d: a read-only file was written\n", i); ++diff; }
        } else if (k < 94) {
            fseek(f, 0, SEEK_CUR); long cur = ftell(f); fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, cur, SEEK_SET);
            if (call(K, "GetFileSize", 2, h, 0u) != (uint32_t)size) { printf("op %d: size differs\n", i); ++diff; }
            uint32_t m = rnd(3); long to = rnd((uint32_t)size + (writable && !rnd(20) ? 500 : 1)); if (size > 3000000) to = rnd(1000);
            uint32_t r = call(K, "SetFilePointer", 4, h, (uint32_t)(m == 0 ? to : m == 1 ? to - cur : to - size), 0u, m);
            fseek(f, to, SEEK_SET); if (r != (uint32_t)to) { printf("op %d: seek differs\n", i); ++diff; }
        } else if (k < 95 && writable) { fflush(f); long p = ftell(f); _chsize(_fileno(f), p); fseek(f, p, SEEK_SET); call(K, "SetEndOfFile", 1, h); }
        else if (k < 96) { call(K, "FlushFileBuffers", 1, h); fflush(f); if (!same_file(mine, ref)) { printf("op %d: flushed file differs\n", i); ++diff; } }
        else if (k < 98) { call(K, "CloseHandle", 1, h); fclose(f); h = 0; struct stat st; if (!same_file(mine, ref)) { printf("op %d: file differs after close\n", i); ++diff; } if (!stat(nw, &st)) { printf("leftover .new\n"); ++diff; } }
    }
    if (h) { call(K, "CloseHandle", 1, h); fclose(f); }
    printf("  %d opens\n", opens); check("random operations match the C library", !diff);
    remove(nw); rename(mine, nw);                  /* as if the program died between removing the old file and renaming the new one */
    h = call(K, "CreateFileA", 7, name, 0x80000000u, 0u, 0u, 3u, 0x80u, 0u); check("an unfinished replacement is recovered", h != 0xffffffffu); call(K, "CloseHandle", 1, h);
    check("  with the right contents", same_file(mine, ref));
    printf(bad ? "FAILED\n" : "ALL OK\n"); return bad != 0;
}
