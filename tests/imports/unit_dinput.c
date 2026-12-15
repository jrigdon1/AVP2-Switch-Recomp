// Unit test for the fake DirectInput 7 (runtime/rt_dinput.c). Calls the COM methods through their guest vtables
// exactly like lifted code does (rt_call on the vtable entry, stdcall), and checks each callee pops its arguments.
// Build (MSYS2): gcc -std=gnu11 -O1 -w -Iruntime -o unit_dinput tests/imports/unit_dinput.c runtime/rt.c runtime/rt_env.c
//                runtime/rt_imports.c runtime/rt_bind.c runtime/rt_files.c runtime/rt_win.c runtime/rt_dinput.c runtime/rt_render.c runtime/rt_hostwin.c runtime/rt_thread.c -lm -lgdi32 -luser32
// Run:           ./unit_dinput <any dir>
#include "rt.h"
#include "rt_host.h"
#include <stdarg.h>

/* fake guest callbacks (stdcall, 2 args): they record what they were given */
static char g_dev_names[8][64]; static uint32_t g_dev_types[8], g_ndev;
static char g_obj_names[300][64]; static uint32_t g_obj_type[300], g_obj_ofs[300], g_nobj;
static void cb_dev(CPU* c) { uint32_t p = IARG(c, 0); if (g_ndev < 8) { snprintf(g_dev_names[g_ndev], 64, "%s", (char*)g_mem + p + 40); g_dev_types[g_ndev++] = LD32(p + 36); } c->r[0] = 1; c->r[4] += 12; }
static void cb_obj(CPU* c) { uint32_t p = IARG(c, 0); if (g_nobj < 300) { snprintf(g_obj_names[g_nobj], 64, "%s", (char*)g_mem + p + 32); g_obj_type[g_nobj] = LD32(p + 24); g_obj_ofs[g_nobj++] = LD32(p + 20); } c->r[0] = 1; c->r[4] += 12; }
static void cb_stop(CPU* c) { ++g_ndev; c->r[0] = 0; c->r[4] += 12; }
const RtFunc rt_funcs[] = { { 0x401000u, cb_dev }, { 0x401100u, cb_obj }, { 0x401200u, cb_stop } };
const uint32_t rt_nfuncs = 3;
const RtFuncName rt_func_names[] = { { 0x401000u, "cb_dev" } };
const uint32_t rt_nfunc_names = 1;
const RtImport rt_imports[] = { { 0, "x", "x" } };
const uint32_t rt_nimports = 0;

static CPU cpu;
static int bad;
static void check(const char* what, int ok) { printf("  %-52s %s\n", what, ok ? "ok" : "FAIL"); bad += !ok; }
/* obj->vtbl[idx](obj, args...) */
static uint32_t com(uint32_t obj, uint32_t idx, int n, ...)
{
    va_list ap; va_start(ap, n);
    uint32_t esp = cpu.r[4];
    cpu.r[4] -= 8u + 4u * (uint32_t)n;
    ST32(cpu.r[4], 0xdeadbeefu); ST32(cpu.r[4] + 4, obj);
    for (int i = 0; i < n; ++i) ST32(cpu.r[4] + 8u + 4u * (uint32_t)i, va_arg(ap, uint32_t));
    va_end(ap);
    rt_call(&cpu, LD32(LD32(obj) + 4u * idx));
    /* the dispatcher pops the return address and the callee's stdcall bytes: esp must be back at the caller's */
    if (cpu.r[4] != esp - 8u - 4u * (uint32_t)n + 4u + 4u + 4u * (uint32_t)n) { printf("  FAIL method %u pops wrong size\n", idx); ++bad; }
    cpu.r[4] = esp;
    return cpu.r[0];
}
static uint32_t guid(uint32_t d1, uint16_t d2, uint16_t d3, const char* d4hex)
{
    uint32_t a = rt_malloc(16); ST32(a, d1); ST16(a + 4, d2); ST16(a + 6, d3);
    for (int i = 0; i < 8; ++i) { unsigned x; sscanf(d4hex + 2 * i, "%2x", &x); ST8(a + 8 + (uint32_t)i, x); }
    return a;
}
enum { QI, ADDREF, RELEASE, CREATEDEVICE, ENUMDEVICES, GETDEVICESTATUS };
enum { D_QI, D_ADDREF, D_RELEASE, D_GETCAPS, D_ENUMOBJECTS, D_GETPROP, D_SETPROP, D_ACQUIRE, D_UNACQUIRE, D_GETSTATE, D_GETDATA,
       D_SETFORMAT, D_SETEVENT, D_SETCOOP, D_GETOBJINFO, D_GETDEVINFO, D_POLL = 25 };

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    rt_set_game_root(argv[1]);
    if (rt_env_init()) return 1;
    rt_cpu_init(&cpu); rt_thread_init(&cpu);
    rt_bind_imports();
    uint32_t pp = rt_malloc(4), buf = rt_malloc(4096);

    /* DirectInputCreateA: a stdcall import with 4 args */
    uint32_t esp = cpu.r[4];
    cpu.r[4] -= 20; ST32(cpu.r[4], 0xdeadbeefu); ST32(cpu.r[4] + 4, 0x400000u); ST32(cpu.r[4] + 8, 0x700u); ST32(cpu.r[4] + 12, pp); ST32(cpu.r[4] + 16, 0);
    uint32_t hr = rt_DirectInputCreateA(&cpu); cpu.r[4] = esp;
    uint32_t di = LD32(pp);
    check("DirectInputCreateA(0x700) -> DI_OK and an object", hr == 0 && di != 0);
    cpu.r[4] -= 20; ST32(cpu.r[4] + 8, 0x800u); ST32(cpu.r[4] + 12, pp);
    check("DirectInputCreateA(0x800) refused", rt_DirectInputCreateA(&cpu) != 0 && LD32(pp) == 0); cpu.r[4] = esp;

    uint32_t gKbd = guid(0x6F1D2B61u, 0xD5A0, 0x11CF, "BFC7444553540000"), gMouse = guid(0x6F1D2B60u, 0xD5A0, 0x11CF, "BFC7444553540000");
    uint32_t gDev2 = guid(0x5944E682u, 0xC92E, 0x11CF, "BFC7444553540000"), gJoy = guid(0x6F1D2B70u, 0xD5A0, 0x11CF, "BFC7444553540000");
    uint32_t gXAxis = guid(0xA36D02E0u, 0xC9F3, 0x11CF, "BFC7444553540000"), gButton = guid(0xA36D02F0u, 0xC9F3, 0x11CF, "BFC7444553540000");

    /* EnumDevices: the engine's input_Init enumerates attached devices */
    check("EnumDevices all -> DI_OK", com(di, ENUMDEVICES, 4, 0u, 0x401000u, 0u, 1u) == 0);
    check("  mouse then keyboard, with DirectInput device types", g_ndev == 2 && !strcmp(g_dev_names[0], "Mouse") && (g_dev_types[0] & 255) == 2
          && !strcmp(g_dev_names[1], "Keyboard") && (g_dev_types[1] & 255) == 3);
    g_ndev = 0; com(di, ENUMDEVICES, 4, 3u, 0x401000u, 0u, 1u);
    check("EnumDevices keyboard only", g_ndev == 1 && (g_dev_types[0] & 255) == 3);
    g_ndev = 0; com(di, ENUMDEVICES, 4, 0u, 0x401200u, 0u, 1u);
    check("EnumDevices stops when the callback returns FALSE", g_ndev == 1);
    check("GetDeviceStatus keyboard / joystick", com(di, GETDEVICESTATUS, 1, gKbd) == 0 && com(di, GETDEVICESTATUS, 1, gJoy) != 0);

    /* CreateDevice + QueryInterface(IID_IDirectInputDevice2A), as input_EnableDevice does */
    check("CreateDevice joystick -> DIERR_DEVICENOTREG", com(di, CREATEDEVICE, 3, gJoy, pp, 0u) == 0x80040154u && LD32(pp) == 0);
    check("CreateDevice(GUID_SysMouse)", com(di, CREATEDEVICE, 3, gMouse, pp, 0u) == 0 && LD32(pp));
    uint32_t m1 = LD32(pp);
    check("QueryInterface(IID_IDirectInputDevice2A) -> same object", com(m1, D_QI, 2, gDev2, pp) == 0 && LD32(pp) == m1);
    check("QueryInterface(unknown IID) -> E_NOINTERFACE", com(m1, D_QI, 2, gKbd, pp) == 0x80004002u);
    check("Release after QI keeps the object (refcount 1)", com(m1, D_RELEASE, 0) == 1);
    uint32_t mouse = m1;
    check("SetCooperativeLevel", com(mouse, D_SETCOOP, 2, 0xB00010u, 6u) == 0);
    check("Acquire before SetDataFormat -> DIERR_INVALIDPARAM", com(mouse, D_ACQUIRE, 0) == 0x80070057u);
    uint32_t df = rt_malloc(24); memset(g_mem + df, 0, 24); ST32(df, 24); ST32(df + 4, 16); ST32(df + 8, 1);
    check("SetDataFormat(empty relative format)", com(mouse, D_SETFORMAT, 1, df) == 0);
    check("Acquire -> DI_OK, again -> DI_NOEFFECT", com(mouse, D_ACQUIRE, 0) == 0 && com(mouse, D_ACQUIRE, 0) == 1);
    check("SetDataFormat while acquired -> DIERR_ACQUIRED", com(mouse, D_SETFORMAT, 1, df) == 0x800700AAu);
    check("GetDeviceData unbuffered -> DIERR_NOTBUFFERED", com(mouse, D_GETDATA, 4, 16u, buf, pp, 0u) == 0x80040207u);

    /* EnumObjects + the input_AddTrigger lookups */
    g_nobj = 0;
    check("EnumObjects(DIDFT_ALL) on the mouse", com(mouse, D_ENUMOBJECTS, 3, 0x401100u, 0u, 0u) == 0 && g_nobj == 7);
    check("  X-axis is a relative axis at offset 0", !strcmp(g_obj_names[0], "X-axis") && g_obj_type[0] == 0x001u && g_obj_ofs[0] == 0);
    check("  Button 0 is a push button at DIMOFS_BUTTON0", !strcmp(g_obj_names[3], "Button 0") && (g_obj_type[3] & 0xff) == 4 && g_obj_ofs[3] == 12);
    g_nobj = 0; com(mouse, D_ENUMOBJECTS, 3, 0x401100u, 0u, 0x0Cu);              /* DIDFT_BUTTON */
    check("EnumObjects(DIDFT_BUTTON) -> 4 buttons", g_nobj == 4);
    uint32_t oi = rt_malloc(316); ST32(oi, 316);
    check("GetObjectInfo by offset 4 -> Y-axis", com(mouse, D_GETOBJINFO, 3, oi, 4u, 1u) == 0 && !strcmp((char*)g_mem + oi + 32, "Y-axis"));
    check("  Y-axis GUID = GUID_XAxis + 1", LD32(oi + 4) == LD32(gXAxis) + 1 && !memcmp(g_mem + oi + 8, g_mem + gXAxis + 4, 12));
    check("GetObjectInfo by id (Button 1) guid", com(mouse, D_GETOBJINFO, 3, oi, 0x404u, 2u) == 0 && !memcmp(g_mem + oi + 4, g_mem + gButton, 16));

    /* properties, then the read path of input_SetupDeviceFormats / input_ReadInput */
    uint32_t ph = rt_malloc(24); ST32(ph, 20); ST32(ph + 4, 16); ST32(ph + 8, 0); ST32(ph + 12, 0); ST32(ph + 16, 32);
    check("SetProperty(BUFFERSIZE) while acquired -> DIERR_ACQUIRED", com(mouse, D_SETPROP, 2, 1u, ph) == 0x800700AAu);
    check("Unacquire, again -> DI_NOEFFECT", com(mouse, D_UNACQUIRE, 0) == 0 && com(mouse, D_UNACQUIRE, 0) == 1);
    ST32(df + 12, 8);                                                            /* two objects bound: 8 bytes of state */
    check("SetDataFormat with 8 bytes of state", com(mouse, D_SETFORMAT, 1, df) == 0);
    check("SetProperty(BUFFERSIZE, 32)", com(mouse, D_SETPROP, 2, 1u, ph) == 0);
    ST32(ph + 16, 0);
    check("GetProperty(BUFFERSIZE) -> 32", com(mouse, D_GETPROP, 2, 1u, ph) == 0 && LD32(ph + 16) == 32);
    ST32(ph, 24); ST32(ph + 8, 0x001u); ST32(ph + 12, 2u);
    check("GetProperty(RANGE) on a relative axis -> unsupported", com(mouse, D_GETPROP, 2, 4u, ph) == 0x80004001u);
    check("GetDeviceState before Acquire -> DIERR_NOTACQUIRED", com(mouse, D_GETSTATE, 2, 8u, buf) == 0x8007000Cu);
    com(mouse, D_ACQUIRE, 0);
    memset(g_mem + buf, 0xAB, 64);
    check("GetDeviceState(8) zero-fills exactly 8 bytes", com(mouse, D_GETSTATE, 2, 8u, buf) == 0 && LD32(buf) == 0 && LD32(buf + 4) == 0 && LD8(buf + 8) == 0xAB);
    check("GetDeviceState with the wrong size -> DIERR_INVALIDPARAM", com(mouse, D_GETSTATE, 2, 16u, buf) == 0x80070057u);
    ST32(pp, 1);
    check("GetDeviceData -> DI_OK, 0 events", com(mouse, D_GETDATA, 4, 16u, buf, pp, 0u) == 0 && LD32(pp) == 0);
    check("Poll -> DI_NOEFFECT", com(mouse, D_POLL, 0) == 1);
    uint32_t caps = rt_malloc(44); ST32(caps, 44);
    check("GetCapabilities: attached mouse, 3 axes, 4 buttons", com(mouse, D_GETCAPS, 1, caps) == 0 && LD32(caps + 4) == 1 && (LD32(caps + 8) & 255) == 2
          && LD32(caps + 12) == 3 && LD32(caps + 16) == 4);
    uint32_t dinst = rt_malloc(580); ST32(dinst, 580);
    check("GetDeviceInfo: name + instance GUID", com(mouse, D_GETDEVINFO, 1, dinst) == 0 && !strcmp((char*)g_mem + dinst + 40, "Mouse")
          && !memcmp(g_mem + dinst + 4, g_mem + gMouse, 16));

    /* keyboard: objects are the scan codes, "##<scancode>" bindings match DIDFT_GETINSTANCE */
    check("CreateDevice(GUID_SysKeyboard)", com(di, CREATEDEVICE, 3, gKbd, pp, 0u) == 0);
    uint32_t kbd = LD32(pp);
    g_nobj = 0; com(kbd, D_ENUMOBJECTS, 3, 0x401100u, 0u, 0u);
    int found_w = 0, found_up = 0, all_keys = 1;
    for (uint32_t i = 0; i < g_nobj; ++i) {
        if (((g_obj_type[i] >> 8) & 0xffff) != g_obj_ofs[i] || (g_obj_type[i] & 0xff) != 4) all_keys = 0;
        if (g_obj_ofs[i] == 0x11 && !strcmp(g_obj_names[i], "W")) found_w = 1;
        if (g_obj_ofs[i] == 0xC8 && !strcmp(g_obj_names[i], "Up")) found_up = 1;
    }
    check("keyboard objects: buttons with instance == offset == scan code", g_nobj > 100 && all_keys);
    check("  W = 0x11, Up = 0xC8", found_w && found_up);

    /* live input (rt_input_*), mapped through the engine's own data format: each DIOBJECTDATAFORMAT {pguid, dwOfs,
       dwType, dwFlags} picks a device object, events and state use the engine's dwOfs */
    uint32_t kodf = rt_malloc(32); memset(g_mem + kodf, 0, 32);
    ST32(kodf + 4, 0); ST32(kodf + 8, 0x0Cu | (0x11u << 8));                     /* ##0x11 (W) -> ofs 0 */
    ST32(kodf + 20, 4); ST32(kodf + 24, 0x0Cu | (0xC8u << 8));                   /* ##0xC8 (Up) -> ofs 4 */
    uint32_t kdf = rt_malloc(24); ST32(kdf, 24); ST32(kdf + 4, 16); ST32(kdf + 8, 1); ST32(kdf + 12, 8); ST32(kdf + 16, 2); ST32(kdf + 20, kodf);
    check("keyboard SetDataFormat(W, Up)", com(kbd, D_SETFORMAT, 1, kdf) == 0);
    ST32(ph, 20); ST32(ph + 8, 0); ST32(ph + 12, 0); ST32(ph + 16, 2);
    check("  buffer size 2, Acquire", com(kbd, D_SETPROP, 2, 1u, ph) == 0 && com(kbd, D_ACQUIRE, 0) == 0);
    rt_input_key(0xC8u, 1); rt_input_key(0xC8u, 1); rt_input_key(0x1Eu, 1);     /* repeat and an unbound key: no events */
    memset(g_mem + buf, 0xAB, 64);
    check("GetDeviceState: Up down at the engine's offset 4", com(kbd, D_GETSTATE, 2, 8u, buf) == 0 && LD8(buf + 4) == 0x80 && LD8(buf) == 0 && LD8(buf + 8) == 0xAB);
    ST32(pp, 8);
    check("GetDeviceData PEEK -> 1 event (Up, 0x80)", com(kbd, D_GETDATA, 4, 16u, buf, pp, 1u) == 0 && LD32(pp) == 1 && LD32(buf) == 4 && LD32(buf + 4) == 0x80);
    rt_input_key(0x11u, 1); rt_input_key(0x11u, 0);
    ST32(pp, 8);
    check("buffer of 2 overflows -> DI_BUFFEROVERFLOW, 2 events", com(kbd, D_GETDATA, 4, 16u, buf, pp, 0u) == 1 && LD32(pp) == 2
          && LD32(buf + 16) == 0 && LD32(buf + 20) == 0x80 && LD32(buf + 28) > LD32(buf + 12));
    ST32(pp, 8);
    check("  then empty, DI_OK", com(kbd, D_GETDATA, 4, 16u, buf, pp, 0u) == 0 && LD32(pp) == 0);
    rt_input_key(0xC8u, 0); rt_input_key(0x1Eu, 0);

    uint32_t modf = rt_malloc(32); memset(g_mem + modf, 0, 32);
    ST32(modf, gXAxis); ST32(modf + 4, 0); ST32(modf + 8, 0x03u | 0x00FFFF00u);  /* X axis (any instance) -> ofs 0 */
    ST32(modf + 16, 0); ST32(modf + 20, 4); ST32(modf + 24, 0x0Cu | 0x00FFFF00u); /* first button -> ofs 4 */
    ST32(df + 12, 8); ST32(df + 16, 2); ST32(df + 20, modf);
    ST32(ph + 16, 16);
    check("mouse SetDataFormat(X, button), buffered", com(mouse, D_UNACQUIRE, 0) == 0 && com(mouse, D_SETFORMAT, 1, df) == 0
          && com(mouse, D_SETPROP, 2, 1u, ph) == 0 && com(mouse, D_ACQUIRE, 0) == 0);
    rt_input_mouse(5, 7, 0); rt_input_mouse(-2, 0, 120); rt_input_button(0, 1);
    check("GetDeviceState: X = +3 since the last read, button down", com(mouse, D_GETSTATE, 2, 8u, buf) == 0 && LD32(buf) == 3u && LD8(buf + 4) == 0x80);
    check("  read again: motion consumed", com(mouse, D_GETSTATE, 2, 8u, buf) == 0 && LD32(buf) == 0 && LD8(buf + 4) == 0x80);
    ST32(pp, 16);
    check("GetDeviceData: X +5, X -2, button (Y and wheel unbound)", com(mouse, D_GETDATA, 4, 16u, buf, pp, 0u) == 0 && LD32(pp) == 3
          && LD32(buf + 4) == 5u && LD32(buf + 20) == (uint32_t)-2 && LD32(buf + 32) == 4 && LD32(buf + 36) == 0x80);
    rt_input_button(0, 0);
    check("keyboard Release -> 0 (freed)", com(kbd, D_RELEASE, 0) == 0);
    check("mouse Release -> 0, DirectInput Release -> 0", com(mouse, D_RELEASE, 0) == 0 && com(di, RELEASE, 0) == 0);

    printf(bad ? "%d FAILED\n" : "ALL OK\n", bad);
    return bad ? 1 : 0;
}
