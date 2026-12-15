// Headless implementations of USER32 / GDI32 / ole32 / DirectInput / Miles imports.
// Windows are fake handles with real window procedures; messages come from the platform layer (rt_host.h);
// networking is in rt_net.c, audio in rt_audio.c.
// These get replaced by real implementations (HID input, deko3d, a software mixer) later.
#define _GNU_SOURCE 1
#include "rt.h"
#include "rt_host.h"
#include <time.h>
#include <ctype.h>

#define IMP(name) static uint32_t imp_##name(CPU* c)
#define UNUSED (void)c
static uint32_t g_fake = 0x00B00000u;
static uint32_t fake_handle(void) { g_fake += 0x10u; return g_fake; }
static void gstr(uint32_t a, char* out, size_t n) { size_t i = 0; while (i + 1 < n && LD8(a + i)) { out[i] = (char)LD8(a + i); ++i; } out[i] = 0; }

/* ---------------- printf-style formatting on guest arguments ---------------- */
static uint32_t guest_vformat(uint32_t out, uint32_t fmt, uint32_t cur)
{
    char buf[1100]; size_t n = 0;
    for (uint32_t p = fmt; LD8(p); ++p) {
        char ch = (char)LD8(p);
        if (ch != '%') { if (n < sizeof buf - 1) buf[n++] = ch; continue; }
        char spec[48]; size_t sn = 0; spec[sn++] = '%';
        ++p;
        while (LD8(p) && strchr("-+ 0#", (char)LD8(p))) { if (sn < 8) spec[sn++] = (char)LD8(p); ++p; }
        if (LD8(p) == '*') { sn += (size_t)snprintf(spec + sn, 12, "%d", (int)LD32(cur)); cur += 4; ++p; }
        else while (LD8(p) >= '0' && LD8(p) <= '9') { if (sn < 20) spec[sn++] = (char)LD8(p); ++p; }
        if (LD8(p) == '.') {
            spec[sn++] = '.'; ++p;
            if (LD8(p) == '*') { sn += (size_t)snprintf(spec + sn, 12, "%d", (int)LD32(cur)); cur += 4; ++p; }
            else while (LD8(p) >= '0' && LD8(p) <= '9') { if (sn < 30) spec[sn++] = (char)LD8(p); ++p; }
        }
        int is_h = 0;
        while (LD8(p) == 'l' || LD8(p) == 'h' || LD8(p) == 'L') { if (LD8(p) == 'h') is_h = 1; ++p; }
        char t = (char)LD8(p), piece[600] = {0};
        if (!t) break;
        switch (t) {
        case 'd': case 'i': { spec[sn++] = 'd'; spec[sn] = 0; uint32_t a = LD32(cur); cur += 4; snprintf(piece, sizeof piece, spec, is_h ? (int)(int16_t)a : (int)a); break; }
        case 'u': case 'x': case 'X': case 'o': { spec[sn++] = t; spec[sn] = 0; uint32_t a = LD32(cur); cur += 4; snprintf(piece, sizeof piece, spec, is_h ? (unsigned)(uint16_t)a : (unsigned)a); break; }
        case 'c': { spec[sn++] = 'c'; spec[sn] = 0; uint32_t a = LD32(cur); cur += 4; snprintf(piece, sizeof piece, spec, (int)(a & 0xffu)); break; }
        case 's': { spec[sn++] = 's'; spec[sn] = 0; uint32_t a = LD32(cur); cur += 4; char tmp[300]; if (a) gstr(a, tmp, sizeof tmp); else strcpy(tmp, "(null)"); snprintf(piece, sizeof piece, spec, tmp); break; }
        case 'p': { uint32_t a = LD32(cur); cur += 4; snprintf(piece, sizeof piece, "%08X", a); break; }
        case '%': piece[0] = '%'; break;
        default: piece[0] = '%'; piece[1] = t; break;
        }
        for (const char* q = piece; *q && n < sizeof buf - 1; ++q) buf[n++] = *q;
    }
    buf[n] = 0;
    memcpy(g_mem + out, buf, n + 1);
    return (uint32_t)n;
}
IMP(wsprintfA) { return guest_vformat(IARG(c, 0), IARG(c, 1), c->r[4] + 4u + 8u); }          /* cdecl varargs: args follow the two fixed ones */
IMP(wvsprintfA) { return guest_vformat(IARG(c, 0), IARG(c, 1), IARG(c, 2)); }                /* stdcall: third argument points to the argument list */

/* ---------------- USER32 ---------------- */
IMP(zero) { UNUSED; return 0; }
IMP(one) { UNUSED; return 1; }
IMP(handle) { UNUSED; return fake_handle(); }
IMP(GetWindowRect) { uint32_t p = IARG(c, 1); ST32(p, 0); ST32(p + 4, 0); ST32(p + 8, 640); ST32(p + 12, 480); return 1; }
IMP(GetClientRect) { uint32_t p = IARG(c, 1); ST32(p, 0); ST32(p + 4, 0); ST32(p + 8, 640); ST32(p + 12, 480); return 1; }
/* guest windows sit at the screen origin without a frame: client and screen coordinates are the same */
IMP(ClientToScreen) { (void)c; return 1; }
IMP(AdjustWindowRect) { (void)c; return 1; }
void (*rt_on_message)(const char* text);                       /* a platform layer shows it to the player */
IMP(MessageBoxA) { char t[300], cap[100]; gstr(IARG(c, 1), t, sizeof t); gstr(IARG(c, 2), cap, sizeof cap); fprintf(stderr, "[MessageBox] %s: %s\n", cap, t); rt_backtrace(c); if (rt_on_message) rt_on_message(t); return 1; }
IMP(BeginPaint) { memset(g_mem + IARG(c, 1), 0, 64); return fake_handle(); }
IMP(LoadStringA) { return rt_load_string(IARG(c, 0), IARG(c, 1), IARG(c, 2), IARG(c, 3)); }

/* ---------------- GDI32 ---------------- */
#define GDI(n) uint32_t rt_gdi_##n(CPU* c);                 /* rt_font.c */
GDI(CreateFontA) GDI(CreateCompatibleDC) GDI(CreateDIBSection) GDI(SelectObject) GDI(DeleteObject) GDI(DeleteDC) GDI(SetTextColor) GDI(SetBkColor) GDI(SetBkMode)
GDI(SetTextCharacterExtra) GDI(GetTextCharacterExtra) GDI(GetTextExtentPoint32A) GDI(Rectangle) GDI(TextOutA)

/* ---------------- ole32 / DirectInput ---------------- */
uint32_t rt_CoCreateInstance(CPU* c);                          /* rt_dmusic.c: DirectMusic, the only COM server the engine asks for */


/* ---------------- Miles Sound System: clock and memory (the rest: rt_audio.c) ---------------- */
IMP(AIL_ms_count) { UNUSED; return (uint32_t)(rt_now_us() / 1000u); }
IMP(AIL_mem_alloc_lock) { return rt_malloc(IARG(c, 0)); }

/* Window longs: GetWindowLongA/SetWindowLongA keep per-window values (GWL_WNDPROC subclassing, GWL_USERDATA...) */
typedef struct { uint32_t hwnd; int32_t idx; uint32_t val; } WinLong;
static WinLong g_wl[256]; static uint32_t g_nwl;
static WinLong* wl_find(uint32_t hwnd, int32_t idx, int make)
{
    for (uint32_t i = 0; i < g_nwl; ++i) if (g_wl[i].hwnd == hwnd && g_wl[i].idx == idx) return &g_wl[i];
    if (!make || g_nwl >= 256) return NULL;
    g_wl[g_nwl] = (WinLong){ hwnd, idx, 0 };
    return &g_wl[g_nwl++];
}
IMP(GetWindowLongA)
{
    int32_t idx = (int32_t)IARG(c, 1); WinLong* w = wl_find(IARG(c, 0), idx, 0);
    if (w) return w->val;
    if (idx == -16) return 0x10CF0000u;                                    /* GWL_STYLE: WS_OVERLAPPEDWINDOW | WS_VISIBLE */
    return 0;
}
IMP(SetWindowLongA) { WinLong* w = wl_find(IARG(c, 0), (int32_t)IARG(c, 1), 1); if (!w) return 0; uint32_t old = w->val; w->val = IARG(c, 2); return old; }
IMP(CallWindowProcA)    /* (proc, hwnd, msg, wparam, lparam): calls a guest window procedure (stdcall, 4 args) */
{
    uint32_t proc = IARG(c, 0);
    if (!proc) return 0;
    uint32_t a[4] = { IARG(c, 1), IARG(c, 2), IARG(c, 3), IARG(c, 4) };
    return rt_guest_call(c, proc, a, 4);
}
IMP(MapWindowPoints) { UNUSED; return 0; }                              /* every window sits at the screen origin */

/* ---------------- windows, classes and the guest message queue ----------------
   RegisterClassA remembers each class's window procedure, CreateWindowExA stores it as the window's GWL_WNDPROC
   (so subclassing with SetWindowLongA works, e.g. cshell's HookWindow), PeekMessageA reads a queue that the
   platform layer fills (rt_input_post_msg) and DispatchMessageA calls the window's current procedure. */
#define WM_QUIT 0x0012u
typedef struct { char name[64]; uint32_t atom, proc; } WinClass;
static WinClass g_cls[32]; static uint32_t g_ncls;
static uint32_t g_main_hwnd;
static uint32_t cls_proc(uint32_t pname)
{
    char n[64] = { 0 };
    if (pname < 0x10000u) { for (uint32_t i = 0; i < g_ncls; ++i) if (g_cls[i].atom == pname) return g_cls[i].proc; return 0; }
    gstr(pname, n, sizeof n);
    for (uint32_t i = 0; i < g_ncls; ++i) if (!strcasecmp(g_cls[i].name, n)) return g_cls[i].proc;
    return 0;
}
IMP(RegisterClassA)     /* WNDCLASSA: style, lpfnWndProc +4, ..., lpszClassName +36 */
{
    uint32_t wc = IARG(c, 0); if (!wc || g_ncls >= 32) return 0;
    WinClass* k = &g_cls[g_ncls]; memset(k, 0, sizeof *k);
    uint32_t pn = LD32(wc + 36);
    if (pn >= 0x10000u) gstr(pn, k->name, sizeof k->name);
    k->proc = LD32(wc + 4); k->atom = 0xC000u + g_ncls++;
    return k->atom;
}
IMP(CreateWindowExA)    /* (exstyle, class, title, style, x, y, w, h, parent, menu, hinst, param) */
{
    uint32_t h = fake_handle();
    uint32_t proc = cls_proc(IARG(c, 1));
    WinLong* w = wl_find(h, -4, 1); if (w) w->val = proc;                 /* GWL_WNDPROC */
    if (!IARG(c, 8) && !g_main_hwnd) g_main_hwnd = h;
    return h;
}
typedef struct { uint32_t hwnd, msg, wp, lp, time; } QMsg;
#define MSGQ 256
static QMsg g_q[MSGQ]; static uint32_t g_qn;
static uint8_t g_vk[256];
static void q_add(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    if (g_qn >= MSGQ) return;                                              /* full: drop (the guest isn't pumping) */
    g_q[g_qn++] = (QMsg){ hwnd, msg, wp, lp, (uint32_t)(rt_now_us() / 1000u) };
}
void rt_input_post_msg(uint32_t msg, uint32_t wp, uint32_t lp) { if (g_main_hwnd || msg == WM_QUIT) q_add(msg == WM_QUIT ? 0 : g_main_hwnd, msg, wp, lp); }
void rt_input_vk(uint32_t vk, int down) { g_vk[vk & 255u] = down ? 1 : 0; }
IMP(PeekMessageA)       /* (lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg) */
{
    uint32_t pm = IARG(c, 0), hw = IARG(c, 1), lo = IARG(c, 2), hi = IARG(c, 3), rm = IARG(c, 4) & 1u;
    rt_host_pump(); rt_thread_yield();
    for (uint32_t i = 0; i < g_qn; ++i) {
        QMsg* m = &g_q[i];
        if (hw && hw != 0xffffffffu && m->hwnd != hw && m->msg != WM_QUIT) continue;
        if ((lo || hi) && (m->msg < lo || m->msg > hi)) continue;
        ST32(pm, m->hwnd); ST32(pm + 4, m->msg); ST32(pm + 8, m->wp); ST32(pm + 12, m->lp); ST32(pm + 16, m->time);
        ST32(pm + 20, 0); ST32(pm + 24, 0);
        if (rm) { memmove(m, m + 1, (g_qn - i - 1) * sizeof *m); --g_qn; }
        return 1;
    }
    return 0;
}
IMP(DispatchMessageA)
{
    uint32_t pm = IARG(c, 0), hwnd = LD32(pm);
    WinLong* w = wl_find(hwnd, -4, 0);
    if (!w || !w->val) return 0;
    uint32_t a[4] = { hwnd, LD32(pm + 4), LD32(pm + 8), LD32(pm + 12) };
    return rt_guest_call(c, w->val, a, 4);
}
IMP(PostQuitMessage) { q_add(0, WM_QUIT, IARG(c, 0), 0); return 0; }

/* cursors: the engine's hardware cursor mode loads a cursor from cres.dll (LoadImageA IMAGE_CURSOR), selects it with
   SetCursor and shows/hides it with ShowCursor's display counter. Guest cursor handles are CUR_BASE + host cursor id
   (id 0 = the system arrow, from LoadCursorA). */
#define CUR_BASE 0x00C10000u
static uint32_t g_cur = CUR_BASE;          /* current guest cursor (0 = none) */
static int32_t g_show;                     /* ShowCursor counter: visible when >= 0 */
static void cursor_update(void) { rt_host_cursor_set(g_cur ? (int)(g_cur - CUR_BASE) : -1, g_show >= 0); }
IMP(LoadImageA)           /* (hinst, name, type, cx, cy, flags) */
{
    uint32_t hinst = IARG(c, 0), name = IARG(c, 1), type = IARG(c, 2);
    if (type != 2) return fake_handle();                                        /* bitmaps/icons: only handles */
    if (!hinst) return CUR_BASE;                                                /* a system cursor: the arrow */
    uint32_t sz, grp = rt_find_resource(hinst, name, 12, &sz);                  /* RT_GROUP_CURSOR */
    if (!grp || LD16(grp + 4) == 0) { rt_last_error = 1813; return 0; }
    uint32_t id = LD16(grp + 6 + 12), dsz;                                      /* first entry: ... wResId at +12 */
    uint32_t data = rt_find_resource(hinst, id, 1, &dsz);                       /* RT_CURSOR: hotspot + DIB */
    if (!data) { rt_last_error = 1813; return 0; }
    int h = rt_host_cursor_create(g_mem + data, dsz);
    return h > 0 ? CUR_BASE + (uint32_t)h : CUR_BASE;                           /* headless: the arrow stands in */
}
IMP(LoadCursorA) { (void)c; return CUR_BASE; }
IMP(SetCursor) { uint32_t prev = g_cur, h = IARG(c, 0); g_cur = (h >= CUR_BASE && h < CUR_BASE + 0x10000u) || !h ? h : CUR_BASE; cursor_update(); return prev; }
IMP(ShowCursor) { g_show += IARG(c, 0) ? 1 : -1; cursor_update(); return (uint32_t)g_show; }
IMP(GetAsyncKeyState) { return g_vk[IARG(c, 0) & 255u] ? 0x8000u : 0u; }
IMP(GetKeyboardState) { uint32_t p = IARG(c, 0); if (!p) return 0; for (int i = 0; i < 256; ++i) ST8(p + (uint32_t)i, g_vk[i] ? 0x80u : 0u); return 1; }

/* ---- what the Master Server Patch's cshell.dll asks for on top. Nothing here makes anything up: no disk to ask, no clipboard, no shell, no downloads
   (its updater stays off), no raw mouse input (Windows XP is reported, where the patch uses DirectInput itself), no Steam overlay ---- */
static uint32_t deny(const char* what, uint32_t err, uint32_t r) { static int n; if (n < 40) { ++n; fprintf(stderr, "[patch] %s: not available\n", what); } rt_last_error = err; return r; }
IMP(DeviceIoControl) { UNUSED; return deny("DeviceIoControl", 50, 0); }
/* The patch asks in every multiplayer frame whether x86 hardware breakpoints are set (CONTEXT_DEBUG_REGISTERS = 0x10010). Recompiled code cannot have any: Dr0-3, Dr6, Dr7 are 0.
 * Every other part of a thread's x86 state stays "not available". */
IMP(GetThreadContext) {
    uint32_t ctx = IARG(c, 1), flags = 0;
    if (ctx) memcpy(&flags, g_mem + ctx, 4);
    if (flags != 0x10010u) return deny("GetThreadContext", 50, 0);
    memset(g_mem + ctx + 4, 0, 24);
    return 1;
}
IMP(GetCurrentThread) { UNUSED; return 0xFFFFFFFEu; }
IMP(VirtualProtect) { uint32_t old = IARG(c, 3); if (old) ST32(old, 0x20); return 1; }
IMP(SHGetFolderPathA) { UNUSED; return deny("SHGetFolderPathA", 2, 0x80004005u); }
IMP(ShellExecuteA) { UNUSED; return deny("ShellExecuteA", 2, 2); }
IMP(URLDownloadToFileA) { UNUSED; return deny("URLDownloadToFileA", 2, 0x80004005u); }
IMP(GetRawInputData) { UNUSED; return 0xFFFFFFFFu; }
IMP(MapVirtualKeyA) { uint32_t k = IARG(c, 0), t = IARG(c, 1); return t == 2 && ((k >= '0' && k <= '9') || (k >= 'A' && k <= 'Z') || k == ' ') ? k : 0; }
IMP(SendMessageA) { uint32_t hwnd = IARG(c, 0), m = IARG(c, 1); WinLong* w = wl_find(hwnd, -4, 0); if (!w || !w->val || m == 0x112) return 0; uint32_t a[4] = { hwnd, m, IARG(c, 2), IARG(c, 3) }; return rt_guest_call(c, w->val, a, 4); }
IMP(GetSystemMetrics) { uint32_t i = IARG(c, 0); return i == 0 ? 1280u : i == 1 ? 720u : 0u; }
#define U(name, fn, pop) { "USER32.dll", name, imp_##fn, pop }
#define G(name, fn, pop) { "GDI32.dll", name, imp_##fn, pop }
#define T(name, pop) { "GDI32.dll", #name, rt_gdi_##name, pop }
const RtImpImpl rt_impls_win[] = {
    U("GetClassLongA", zero, 8), U("TranslateMessage", zero, 4), U("DestroyWindow", one, 4), U("DispatchMessageA", DispatchMessageA, 4),
    U("UpdateWindow", one, 4), U("SetCursorPos", one, 8), U("PeekMessageA", PeekMessageA, 20), U("GetWindowRect", GetWindowRect, 8), U("GetClientRect", GetClientRect, 8), U("ClientToScreen", ClientToScreen, 8), U("AdjustWindowRect", AdjustWindowRect, 12),
    U("ShowWindow", zero, 8), U("CreateWindowExA", CreateWindowExA, 48), U("LoadCursorA", LoadCursorA, 8), U("GetDesktopWindow", handle, 0),
    U("RegisterClassA", RegisterClassA, 4), U("DefWindowProcA", zero, 16), U("LoadIconA", handle, 8), U("MessageBoxA", MessageBoxA, 16),
    U("BeginPaint", BeginPaint, 8), U("IsIconic", zero, 4), U("EndPaint", one, 8), U("GetAsyncKeyState", GetAsyncKeyState, 4),
    U("ToAscii", zero, 20), U("GetKeyboardState", GetKeyboardState, 4), U("LoadStringA", LoadStringA, 16), U("ReleaseDC", one, 8),
    U("GetDC", handle, 4), U("SetFocus", handle, 4), U("ClipCursor", one, 4), U("ShowCursor", ShowCursor, 4),
    U("LoadImageA", LoadImageA, 24), U("SetCursor", SetCursor, 4), U("PostQuitMessage", PostQuitMessage, 4),
    U("wvsprintfA", wvsprintfA, 12), U("wsprintfA", wsprintfA, 0),
    U("GetWindowLongA", GetWindowLongA, 8), U("SetWindowLongA", SetWindowLongA, 12), U("CallWindowProcA", CallWindowProcA, 20),
    U("SetWindowPos", one, 28), U("MapWindowPoints", MapWindowPoints, 16),
    G("GetStockObject", handle, 4), T(SetTextColor, 8), T(SelectObject, 8), T(SetBkMode, 8), T(CreateFontA, 56), T(DeleteObject, 4), T(CreateCompatibleDC, 4),
    T(GetTextCharacterExtra, 4), T(GetTextExtentPoint32A, 16), T(SetTextCharacterExtra, 8), T(Rectangle, 20), T(CreateDIBSection, 24), T(TextOutA, 20), T(DeleteDC, 4), T(SetBkColor, 8),
    { "ole32.dll", "CoInitialize", imp_zero, 4 }, { "ole32.dll", "CoUninitialize", imp_zero, 0 }, { "ole32.dll", "CoCreateInstance", rt_CoCreateInstance, 20 },
    { "DINPUT.dll", "DirectInputCreateA", rt_DirectInputCreateA, 16 },
    { "KERNEL32.dll", "DeviceIoControl", imp_DeviceIoControl, 32 }, { "KERNEL32.dll", "GetThreadContext", imp_GetThreadContext, 8 }, { "KERNEL32.dll", "GetCurrentThread", imp_GetCurrentThread, 0 },
    { "KERNEL32.dll", "VirtualProtect", imp_VirtualProtect, 16 }, { "KERNEL32.dll", "GlobalLock", imp_zero, 4 }, { "KERNEL32.dll", "GlobalUnlock", imp_zero, 4 },
    { "SHELL32.dll", "SHGetFolderPathA", imp_SHGetFolderPathA, 20 }, { "SHELL32.dll", "ShellExecuteA", imp_ShellExecuteA, 24 }, { "urlmon.dll", "URLDownloadToFileA", imp_URLDownloadToFileA, 20 },
    U("OpenClipboard", zero, 4), U("CloseClipboard", zero, 0), U("GetClipboardData", zero, 4), U("GetRawInputData", GetRawInputData, 20), U("RegisterRawInputDevices", zero, 12),
    U("MapVirtualKeyA", MapVirtualKeyA, 8), U("SendMessageA", SendMessageA, 16), U("GetSystemMetrics", GetSystemMetrics, 4),
    { "steamworks.dll", "InitializeSteamworks", imp_zero, 0 }, { "steamworks.dll", "CloseSteamworks", imp_zero, 0 }, { "steamworks.dll", "IsOverlayEnabled", imp_zero, 0 }, { "steamworks.dll", "SteamworksFlush", imp_zero, 0 },
    { "mss32.dll", "_AIL_ms_count@0", imp_AIL_ms_count, 0 }, { "mss32.dll", "_AIL_mem_alloc_lock@4", imp_AIL_mem_alloc_lock, 4 },
};
const uint32_t rt_nimpls_win = sizeof rt_impls_win / sizeof rt_impls_win[0];

/* AVP2_KEYS="frame:key,frame:key,...": scripted key presses for automated runs, injected exactly like real ones
   (DirectInput + key state + WM_KEYDOWN/WM_KEYUP); each key is held for 4 frames. key = up/down/left/right/enter/
   esc/space/tab/backspace/f1..f10, a letter or digit, or vk:scan in hex (e.g. 26:c8, +0x80 in scan = extended). */
static void script_key(uint32_t vk, uint32_t scan, int down)
{
    uint32_t lp = 1u | ((scan & 0x7fu) << 16) | ((scan & 0x80u) ? 1u << 24 : 0u) | (down ? 0u : 0xC0000000u);
    rt_input_key(scan, down); rt_input_vk(vk, down);
    rt_input_post_msg(down ? 0x0100u : 0x0101u, vk, lp);
    if (down && ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') || vk == ' ' || vk == 0x0D || vk == 0x1B || vk == 0x08))
        rt_input_post_msg(0x0102u, (vk >= 'A' && vk <= 'Z') ? vk + 32u : vk, lp);              /* WM_CHAR */
}
/* a key press from a platform layer without a keyboard (the Switch controller): same path as the scripted keys */
void rt_input_keypress(uint32_t vk, uint32_t scan, int down) { script_key(vk, scan, down); }
static int key_by_name(const char* n, size_t len, uint32_t* vk, uint32_t* scan)
{
    static const struct { const char* n; uint32_t vk, scan; } t[] = {
        { "up", 0x26, 0xC8 }, { "down", 0x28, 0xD0 }, { "left", 0x25, 0xCB }, { "right", 0x27, 0xCD }, { "enter", 0x0D, 0x1C },
        { "esc", 0x1B, 0x01 }, { "space", 0x20, 0x39 }, { "tab", 0x09, 0x0F }, { "backspace", 0x08, 0x0E },
        { "f1", 0x70, 0x3B }, { "f2", 0x71, 0x3C }, { "f3", 0x72, 0x3D }, { "f4", 0x73, 0x3E }, { "f5", 0x74, 0x3F },
        { "f6", 0x75, 0x40 }, { "f7", 0x76, 0x41 }, { "f8", 0x77, 0x42 }, { "f9", 0x78, 0x43 }, { "f10", 0x79, 0x44 },
    };
    static const char letters[] = "qwertyuiop\0\0\0\0asdfghjkl\0\0\0\0\0zxcvbnm";       /* scan codes 0x10.. */
    for (size_t i = 0; i < sizeof t / sizeof t[0]; ++i)
        if (strlen(t[i].n) == len && !strncasecmp(n, t[i].n, len)) { *vk = t[i].vk; *scan = t[i].scan; return 1; }
    if (len == 1) {
        char ch = (char)tolower((unsigned char)n[0]);
        if (ch >= '1' && ch <= '9') { *vk = (uint32_t)ch; *scan = 2u + (uint32_t)(ch - '1'); return 1; }
        if (ch == '0') { *vk = '0'; *scan = 0x0B; return 1; }
        for (uint32_t i = 0; i < sizeof letters - 1; ++i) if (letters[i] == ch) { *vk = (uint32_t)toupper(ch); *scan = 0x10u + i; return 1; }
    }
    unsigned a, b; char buf[32];
    if (len < sizeof buf) { memcpy(buf, n, len); buf[len] = 0; if (sscanf(buf, "%x:%x", &a, &b) == 2) { *vk = a; *scan = b; return 1; } }
    return 0;
}
/* On-screen keyboard. When a text field starts being edited the platform's keyboard opens with its text. The result goes through the game's own typing
   path (WM_CHAR, so a field's character rules still hold), then Enter; a cancelled keyboard is Esc. AVP2_TEXT=... (or <cancel>) answers instead of a keyboard (tests). */
volatile int rt_text_busy, rt_text_held;
static struct { uint32_t edit, text, cursor, size, frame, used; } g_tx; static uint32_t g_txframe;
#ifndef __SWITCH__
int rt_host_text(const char* title, const char* now, char* out, int max) { (void)title; (void)now; (void)out; (void)max; return -1; }
#endif
void rt_text_seen(uint32_t edit, uint32_t text, uint32_t cursor, uint32_t size)
{
    if (edit != g_tx.edit || g_txframe - g_tx.frame > 10u) g_tx.used = 0;          /* another field, or this one again after a pause */
    g_tx.edit = edit; g_tx.text = text; g_tx.cursor = cursor; g_tx.size = size; g_tx.frame = g_txframe;
}
/* what a field is for: the labels are controls of their own, but the sizes the pages create their fields with are the same in all three games */
static const char* text_title(uint32_t size)
{
    switch (size) {
    case 0x16: return "Player name";    case 0x10: return "Profile name";   case 0x20: return "Server name";   case 0x18: return "Server address";
    case 0x07: return "Port";           case 0x0c: case 0x12: return "Password";   case 0x0a: return "Bandwidth";   default: return "";
    }
}
static void text_tick(void)
{
    static char out[128]; static int ok, pos, wait, none;
    ++g_txframe;
    int live = g_tx.edit && g_txframe - g_tx.frame <= 3u;
    if (!rt_text_busy) {
        if (!live || g_tx.used || none || g_tx.size < 4u) return;
        char now[128]; int max = (int)(g_tx.size < 120u ? g_tx.size : 120u) - 2, n = 0;       /* the field takes size - 2 characters */
        while (n < max && LD8(g_tx.text + (uint32_t)n)) { now[n] = (char)LD8(g_tx.text + (uint32_t)n); ++n; }
        now[n] = 0; g_tx.used = 1; out[0] = 0;
        const char* t = getenv("AVP2_TEXT");
        if (t && !strcmp(t, "<cancel>")) ok = 0; else if (t) { snprintf(out, sizeof out, "%.*s", max, t); ok = 1; } else ok = rt_host_text(text_title(g_tx.size), now, out, max);
        if (ok < 0) { none = 1; return; }
        int k = 0; for (int i = 0; out[i]; ++i) if (out[i] >= 0x20 && out[i] < 0x7f && k < max) out[k++] = out[i];
        out[k] = 0; pos = -1; wait = 0; rt_text_busy = 1; g_tx.frame = g_txframe;
        fprintf(stderr, "[text] \"%s\" field of %u characters (%d now): %s, %d characters\n", text_title(g_tx.size), g_tx.size, n, ok ? "entered" : "cancelled", k);
        return;
    }
    if (pos < 0) {                                                     /* the button that closed the keyboard must not reach the game */
        g_tx.frame = g_txframe;
        if (rt_text_held) { wait = 0; return; }
        if (++wait < 4) return;
        pos = 0; wait = 0;
        if (ok) { ST8(g_tx.text, 0); ST32(g_tx.cursor, 0); }
        return;
    }
    if (!live && wait < 3) { rt_text_busy = 0; return; }               /* the page is gone */
    if (ok) {
        for (int k = 0; k < 8 && out[pos]; ++k) rt_input_post_msg(0x0102u, (uint8_t)out[pos++], 1);
        if (out[pos]) return;
    }
    if (++wait == 3) { if (ok) rt_input_keypress(0x0D, 0x1C, 1); else rt_input_keypress(0x1B, 0x01, 1); }
    else if (wait == 7) { if (ok) rt_input_keypress(0x0D, 0x1C, 0); else rt_input_keypress(0x1B, 0x01, 0); }
    else if (wait == 12) rt_text_busy = 0;
}
void rt_input_script_tick(uint32_t frame)
{
    text_tick();
    const char* s = getenv("AVP2_KEYS");
    if (!s) return;
    while (*s) {
        char* end; unsigned long f = strtoul(s, &end, 10);
        if (end == s || *end != ':') { fprintf(stderr, "[keys] AVP2_KEYS: expected frame:key at '%s'\n", s); return; }
        const char* k = end + 1; size_t len = strcspn(k, ",");
        uint32_t vk, scan; unsigned long hold = 4;
        const char* star = memchr(k, '*', len);                     /* frame:key*N = hold the key N frames */
        size_t full = len;
        if (star) { hold = strtoul(star + 1, NULL, 10); if (!hold) hold = 4; len = (size_t)(star - k); }
        if (len > 2 && (k[0] == 'm' || k[0] == 'M') && (k[1] == 'x' || k[1] == 'y')) {   /* mx+40 / my-40: mouse motion per frame, 4 frames */
            int v = atoi(k + 2);
            if (frame >= f && frame < f + 4) rt_input_mouse(k[1] == 'x' ? v : 0, k[1] == 'y' ? v : 0, 0);
            if (frame == f) fprintf(stderr, "[keys] frame %u: %.*s\n", frame, (int)len, k);
        }
        else if (k[0] == '@') {                                  /* @X/Y: a mouse click in a menu, in guest screen pixels */
            unsigned x, y; if (sscanf(k + 1, "%u/%u", &x, &y) != 2) x = y = 0;
            uint32_t lp = (x & 0xffffu) | (y << 16);
            if (frame == f) { fprintf(stderr, "[keys] frame %u: click %u,%u\n", frame, x, y); rt_input_post_msg(0x0200u, 0, lp); }
            else if (frame == f + 4) { rt_input_vk(1, 1); rt_input_post_msg(0x0201u, 1, lp); }
            else if (frame == f + 8) { rt_input_vk(1, 0); rt_input_post_msg(0x0202u, 0, lp); }
        }
        else if (len == 3 && k[0] == 'm' && k[1] == 'b' && k[2] >= '1' && k[2] <= '3') {   /* mb1..mb3: mouse button held */
            if (frame == f) { fprintf(stderr, "[keys] frame %u: %.*s down\n", frame, (int)len, k); rt_input_button(k[2] - '1', 1); }
            else if (frame == f + hold) rt_input_button(k[2] - '1', 0);
        }
        else if (!key_by_name(k, len, &vk, &scan)) { if (frame == 1) fprintf(stderr, "[keys] unknown key '%.*s'\n", (int)len, k); }
        else if (frame == f) { fprintf(stderr, "[keys] frame %u: %.*s down\n", frame, (int)len, k); script_key(vk, scan, 1); }
        else if (frame == f + hold) script_key(vk, scan, 0);
        s = k + full; if (*s == ',') ++s;
    }
}
