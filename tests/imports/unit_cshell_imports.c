// Unit test for the host stubs added for cshell.dll (registry, ini files, file ops, time, window longs, WSOCK32).
// Calls each implementation directly with its arguments on a guest stack. No lifted code needed.
// Build (MSYS2): gcc -std=gnu11 -O1 -w -Iruntime -o unit_imp tests/imports/unit_cshell_imports.c runtime/rt.c
//                runtime/rt_env.c runtime/rt_imports.c runtime/rt_bind.c runtime/rt_files.c runtime/rt_win.c
//                runtime/rt_dinput.c runtime/rt_render.c runtime/rt_hostwin.c runtime/rt_thread.c -lm -lgdi32 -luser32
// Run:           ./unit_imp <empty scratch dir>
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

int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: unit_imp <scratch dir>\n"); return 2; }
    rt_set_game_root(argv[1]);
    if (rt_env_init()) return 1;
    rt_cpu_init(&cpu); rt_thread_init(&cpu);
    rt_bind_imports();                                         /* installs the import dispatcher used by rt_call */
    const char* K = "KERNEL32.dll", *U = "USER32.dll", *A = "ADVAPI32.dll", *W = "WSOCK32.dll";
    uint32_t buf = rt_malloc(4096), p = rt_malloc(64), q = rt_malloc(64);

    /* SetErrorMode returns the previous mode */
    call(K, "SetErrorMode", 1, 0x8001u);
    check("SetErrorMode returns previous mode", call(K, "SetErrorMode", 1, 0u) == 0x8001u);

    /* directories and files */
    check("CreateDirectoryA new dir", call(K, "CreateDirectoryA", 2, gs("C:\\avp2\\Save"), 0u) == 1);
    check("CreateDirectoryA existing -> ERROR_ALREADY_EXISTS", call(K, "CreateDirectoryA", 2, gs("C:\\avp2\\Save"), 0u) == 0 && rt_last_error == 183);
    uint32_t of = rt_malloc(136);
    check("OpenFile OF_EXIST on missing file fails", call(K, "OpenFile", 3, gs("Save\\a.sav"), of, 0x4000u) == 0xffffffffu && LD16(of + 2) == 2);
    uint32_t h = call(K, "OpenFile", 3, gs("Save\\a.sav"), of, 0x1001u);                       /* OF_CREATE | OF_WRITE */
    check("OpenFile OF_CREATE gives a file handle", h != 0xffffffffu);
    uint32_t wr = rt_malloc(4); memcpy(g_mem + buf, "hello", 5);
    check("WriteFile on that handle", call(K, "WriteFile", 5, h, buf, 5u, wr, 0u) == 1 && LD32(wr) == 5);
    check("SetFileTime accepted", call(K, "SetFileTime", 4, h, 0u, 0u, 0u) == 1);
    call(K, "CloseHandle", 1, h);
    check("OpenFile OF_EXIST on existing file", call(K, "OpenFile", 3, gs("Save\\a.sav"), of, 0x4000u) == 1 && gstreq(of + 8, "Save\\a.sav"));
    check("MoveFileA", call(K, "MoveFileA", 2, gs("Save\\a.sav"), gs("Save\\b.sav")) == 1);
    uint32_t h2 = call(K, "OpenFile", 3, gs("Save\\c.sav"), of, 0x1000u); call(K, "CloseHandle", 1, h2);
    check("MoveFileA onto existing file fails", h2 != 0xffffffffu
          && call(K, "MoveFileA", 2, gs("Save\\b.sav"), gs("Save\\c.sav")) == 0 && rt_last_error == 183);
    check("RemoveDirectoryA on non-empty dir fails", call(K, "RemoveDirectoryA", 1, gs("C:\\avp2\\Save")) == 0);
    check("DeleteFileA x2", call(K, "DeleteFileA", 1, gs("Save\\b.sav")) == 1 && call(K, "DeleteFileA", 1, gs("Save\\c.sav")) == 1);
    check("DeleteFileA missing -> ERROR_FILE_NOT_FOUND", call(K, "DeleteFileA", 1, gs("Save\\b.sav")) == 0 && rt_last_error == 2);
    check("RemoveDirectoryA empty dir", call(K, "RemoveDirectoryA", 1, gs("C:\\avp2\\Save")) == 1);
    check("CreateProcessA refused", call(K, "CreateProcessA", 10, gs("x.exe"), 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u) == 0);

    /* time: 2001-09-09 01:46:40 UTC = unix 1000000000 */
    ST16(p, 2001); ST16(p + 2, 9); ST16(p + 4, 0); ST16(p + 6, 9); ST16(p + 8, 1); ST16(p + 10, 46); ST16(p + 12, 40); ST16(p + 14, 250);
    uint64_t want = 1000000000ull * 10000000ull + 2500000ull + 116444736000000000ull;
    check("SystemTimeToFileTime", call(K, "SystemTimeToFileTime", 2, p, q) == 1 && (LD32(q) | ((uint64_t)LD32(q + 4) << 32)) == want);
    call(K, "FileTimeToSystemTime", 2, q, buf);
    check("FileTimeToSystemTime round trip", LD16(buf) == 2001 && LD16(buf + 6) == 9 && LD16(buf + 10) == 46 && LD16(buf + 14) == 250);
    ST16(p + 2, 13);
    check("SystemTimeToFileTime rejects month 13", call(K, "SystemTimeToFileTime", 2, p, q) == 0);
    check("LocalFileTimeToFileTime copies", call(K, "LocalFileTimeToFileTime", 2, q, buf) == 1 && LD32(buf) == LD32(q));
    uint32_t ev = call(K, "CreateEventA", 4, 0u, 0u, 1u, 0u);
    check("WaitForSingleObjectEx signaled / timeout", call(K, "WaitForSingleObjectEx", 3, ev, 0u, 0u) == 0 && call(K, "WaitForSingleObjectEx", 3, ev, 0u, 0u) == 0x102);

    /* ini files */
    uint32_t ini = gs("C:\\avp2\\test.ini");
    check("WritePrivateProfileStringA new file", call(K, "WritePrivateProfileStringA", 4, gs("Main"), gs("Name"), gs("Ripley"), ini) == 1);
    call(K, "WritePrivateProfileStringA", 4, gs("Main"), gs("Lives"), gs("3"), ini);
    call(K, "WritePrivateProfileStringA", 4, gs("Video"), gs("Width"), gs("640"), ini);
    call(K, "WritePrivateProfileStringA", 4, gs("Main"), gs("Level"), gs("2"), ini);     /* goes into the first section */
    call(K, "WritePrivateProfileStringA", 4, gs("main"), gs("NAME"), gs("Hicks"), ini);  /* replace, case-insensitive */
    uint32_t r = call(K, "GetPrivateProfileStringA", 6, gs("Main"), gs("name"), gs("def"), buf, 100u, ini);
    check("GetPrivateProfileStringA replaced value", r == 5 && gstreq(buf, "Hicks"));
    r = call(K, "GetPrivateProfileStringA", 6, gs("Main"), gs("Level"), gs("def"), buf, 100u, ini);
    check("key added to a non-last section", r == 1 && gstreq(buf, "2"));
    r = call(K, "GetPrivateProfileStringA", 6, gs("Video"), gs("Height"), gs("  480 "), buf, 100u, ini);
    check("missing key -> trimmed default", r == 3 && gstreq(buf, "480"));
    r = call(K, "GetPrivateProfileStringA", 6, gs("Main"), gs("Name"), gs(""), buf, 3u, ini);
    check("truncation to buffer size", r == 2 && gstreq(buf, "Hi"));
    r = call(K, "GetPrivateProfileStringA", 6, 0u, 0u, gs(""), buf, 100u, ini);
    check("section list", r == 11 && !memcmp(g_mem + buf, "Main\0Video\0\0", 12));
    r = call(K, "GetPrivateProfileStringA", 6, gs("Main"), 0u, gs(""), buf, 100u, ini);
    check("key list", r == 17 && !memcmp(g_mem + buf, "NAME\0Lives\0Level\0\0", 18));
    call(K, "WritePrivateProfileStringA", 4, gs("Main"), gs("Lives"), 0u, ini);           /* delete key */
    call(K, "WritePrivateProfileStringA", 4, gs("Video"), 0u, 0u, ini);                   /* delete section */
    r = call(K, "GetPrivateProfileStringA", 6, 0u, 0u, gs(""), buf, 100u, ini);
    check("delete key + delete section", r == 5 && !memcmp(g_mem + buf, "Main\0\0", 6)
          && call(K, "GetPrivateProfileStringA", 6, gs("Main"), gs("Lives"), gs("x"), buf, 100u, ini) == 1);
    r = call(K, "GetPrivateProfileStringA", 6, gs("A"), gs("B"), gs("dflt"), buf, 100u, gs("avp2.ini"));
    check("bare file name (Windows dir), missing -> default", r == 4 && gstreq(buf, "dflt"));

    /* registry */
    uint32_t hk = rt_malloc(4), disp = rt_malloc(4), ty = rt_malloc(4), cb = rt_malloc(4);
    uint32_t sub = gs("Software\\Monolith Productions\\Aliens vs. Predator 2\\1.0");
    check("RegOpenKeyExA missing key -> 2", call(A, "RegOpenKeyExA", 5, 0x80000002u, sub, 0u, 0x20019u, hk) == 2);
    check("RegCreateKeyExA creates", call(A, "RegCreateKeyExA", 9, 0x80000002u, sub, 0u, 0u, 0u, 0xf003fu, 0u, hk, disp) == 0 && LD32(disp) == 1);
    uint32_t key = LD32(hk);
    ST32(buf, 0x12345678u);
    check("RegSetValueExA DWORD", call(A, "RegSetValueExA", 6, key, gs("Detail"), 0u, 4u, buf, 4u) == 0);
    check("RegSetValueExA string", call(A, "RegSetValueExA", 6, key, gs("InstallDir"), 0u, 1u, gs("C:\\avp2"), 8u) == 0);
    call(A, "RegCloseKey", 1, key);
    check("RegCreateKeyExA existing -> REG_OPENED_EXISTING_KEY", call(A, "RegCreateKeyExA", 9, 0x80000002u, sub, 0u, 0u, 0u, 0xf003fu, 0u, hk, disp) == 0 && LD32(disp) == 2);
    call(A, "RegCloseKey", 1, LD32(hk));
    check("RegOpenKeyExA parent key exists", call(A, "RegOpenKeyExA", 5, 0x80000002u, gs("Software\\Monolith Productions"), 0u, 0x20019u, hk) == 0);
    call(A, "RegCloseKey", 1, LD32(hk));
    check("RegOpenKeyExA now succeeds", call(A, "RegOpenKeyExA", 5, 0x80000002u, sub, 0u, 0x20019u, hk) == 0);
    key = LD32(hk);
    ST32(cb, 2);
    check("RegQueryValueExA small buffer -> ERROR_MORE_DATA", call(A, "RegQueryValueExA", 6, key, gs("InstallDir"), 0u, ty, buf, cb) == 234 && LD32(cb) == 8);
    ST32(cb, 100);
    check("RegQueryValueExA string", call(A, "RegQueryValueExA", 6, key, gs("installdir"), 0u, ty, buf, cb) == 0 && LD32(ty) == 1 && gstreq(buf, "C:\\avp2"));
    ST32(cb, 4);
    check("RegQueryValueExA DWORD", call(A, "RegQueryValueExA", 6, key, gs("Detail"), 0u, ty, buf, cb) == 0 && LD32(buf) == 0x12345678u && LD32(ty) == 4);
    check("RegQueryValueExA missing value -> 2", call(A, "RegQueryValueExA", 6, key, gs("Nope"), 0u, ty, buf, cb) == 2);
    call(A, "RegCloseKey", 1, key);
    check("RegDeleteKeyA with subkeys -> denied", call(A, "RegDeleteKeyA", 2, 0x80000002u, gs("Software\\Monolith Productions")) == 5);
    char regfile[600]; snprintf(regfile, sizeof regfile, "%s/_win/registry.txt", argv[1]);
    FILE* f = fopen(regfile, "rb"); char txt[2000] = ""; if (f) { txt[fread(txt, 1, sizeof txt - 1, f)] = 0; fclose(f); }
    check("registry persisted to _win/registry.txt", strstr(txt, "\tDetail\t4\t78563412") != NULL);
    check("RegDeleteKeyA leaf key", call(A, "RegDeleteKeyA", 2, 0x80000002u, sub) == 0
          && call(A, "RegOpenKeyExA", 5, 0x80000002u, sub, 0u, 0x20019u, hk) == 2);
    check("RegOpenKeyExA bad handle -> 6", call(A, "RegOpenKeyExA", 5, 0x1234u, sub, 0u, 0u, hk) == 6);

    /* USER32 */
    check("GetWindowLongA unset GWL_USERDATA -> 0", call(U, "GetWindowLongA", 2, 0xB00010u, (uint32_t)-21) == 0);
    check("SetWindowLongA returns previous", call(U, "SetWindowLongA", 3, 0xB00010u, (uint32_t)-4, 0x1111u) == 0
          && call(U, "SetWindowLongA", 3, 0xB00010u, (uint32_t)-4, FAKE_PROC) == 0x1111u);
    check("GetWindowLongA reads it back", call(U, "GetWindowLongA", 2, 0xB00010u, (uint32_t)-4) == FAKE_PROC);
    uint32_t esp = cpu.r[4];
    check("CallWindowProcA calls a guest wndproc", call(U, "CallWindowProcA", 5, FAKE_PROC, 0xB00010u, 7u, 100u, 0u) == 7u + 200u && cpu.r[4] == esp);
    check("SetWindowPos / MapWindowPoints", call(U, "SetWindowPos", 7, 0u, 0u, 0u, 0u, 0u, 0u, 0u) == 1 && call(U, "MapWindowPoints", 4, 0u, 0u, p, 1u) == 0);

    /* classes, window procedures and the message queue the platform layer fills (rt_host.h) */
    uint32_t wc = rt_malloc(40); memset(g_mem + wc, 0, 40); ST32(wc + 4, FAKE_PROC); ST32(wc + 36, gs("LithTech"));
    uint32_t atom = call(U, "RegisterClassA", 1, wc);
    check("RegisterClassA returns an atom", atom >= 0xC000u);
    uint32_t hw = call(U, "CreateWindowExA", 12, 0u, gs("lithtech"), gs("AVP2"), 0u, 0u, 0u, 640u, 480u, 0u, 0u, 0u, 0u);
    check("CreateWindowExA sets GWL_WNDPROC from the class", hw && call(U, "GetWindowLongA", 2, hw, (uint32_t)-4) == FAKE_PROC);
    uint32_t msg = rt_malloc(28);
    check("PeekMessageA on an empty queue -> 0", call(U, "PeekMessageA", 5, msg, 0u, 0u, 0u, 1u) == 0);
    rt_input_post_msg(0x0100u, 0x26u, 0x00480001u); rt_input_post_msg(0x0200u, 0u, (20u << 16) | 10u);
    check("PeekMessageA filtered to WM_MOUSEMOVE skips WM_KEYDOWN", call(U, "PeekMessageA", 5, msg, hw, 0x200u, 0x200u, 1u) == 1
          && LD32(msg) == hw && LD32(msg + 4) == 0x200u && LD32(msg + 12) == ((20u << 16) | 10u));
    check("PM_NOREMOVE leaves the message queued", call(U, "PeekMessageA", 5, msg, 0u, 0u, 0u, 0u) == 1
          && call(U, "PeekMessageA", 5, msg, 0u, 0u, 0u, 1u) == 1 && LD32(msg + 4) == 0x100u && LD32(msg + 8) == 0x26u);
    check("  then the queue is empty", call(U, "PeekMessageA", 5, msg, 0u, 0u, 0u, 1u) == 0);
    ST32(msg, hw); ST32(msg + 4, 5u); ST32(msg + 8, 9u); ST32(msg + 12, 0u);
    esp = cpu.r[4];
    check("DispatchMessageA calls the window procedure", call(U, "DispatchMessageA", 1, msg) == 5u + 18u && cpu.r[4] == esp);
    check("PostQuitMessage -> WM_QUIT", call(U, "PostQuitMessage", 1, 3u) == 0 && call(U, "PeekMessageA", 5, msg, hw, 0u, 0u, 1u) == 1
          && LD32(msg + 4) == 0x12u && LD32(msg + 8) == 3u);
    rt_input_vk(0x41u, 1);
    check("GetAsyncKeyState follows rt_input_vk", call(U, "GetAsyncKeyState", 1, 0x41u) == 0x8000u && call(U, "GetAsyncKeyState", 1, 0x42u) == 0);
    uint32_t ks = rt_malloc(256);
    check("GetKeyboardState", call(U, "GetKeyboardState", 1, ks) == 1 && LD8(ks + 0x41) == 0x80u && LD8(ks + 0x42) == 0);
    rt_input_vk(0x41u, 0);

    /* WSOCK32 */
    check("inet_addr", call(W, "#10", 1, gs("192.168.1.20")) == (192u | 168u << 8 | 1u << 16 | 20u << 24));
    check("inet_addr bad -> INADDR_NONE", call(W, "#10", 1, gs("300.1.1.1")) == 0xffffffffu && call(W, "#10", 1, gs("1.2.3")) == 0xffffffffu);
    check("inet_ntoa", gstreq(call(W, "#11", 1, 10u | 0u << 8 | 0u << 16 | 7u << 24), "10.0.0.7"));
    check("select/connect/send/recv fail", call(W, "#18", 5, 0u, 0u, 0u, 0u, 0u) == 0xffffffffu && call(W, "#4", 3, 0u, 0u, 0u) == 0xffffffffu
          && call(W, "#19", 4, 0u, 0u, 0u, 0u) == 0xffffffffu && call(W, "#16", 4, 0u, 0u, 0u, 0u) == 0xffffffffu);
    check("__WSAFDIsSet / shutdown / getsockopt", call(W, "#151", 2, 0u, 0u) == 0 && call(W, "#22", 2, 0u, 0u) == 0xffffffffu && call(W, "#7", 5, 0u, 0u, 0u, 0u, 0u) == 0xffffffffu);

    printf(bad ? "%d FAILED\n" : "ALL OK\n", bad);
    return bad ? 1 : 0;
}
