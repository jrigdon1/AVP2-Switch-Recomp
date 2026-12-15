// Platform layer for the Windows host build: a real Win32 window that shows the guest screen, and keyboard/mouse
// input fed into the runtime (rt_host.h). The guest's own windows stay fake (rt_win.c); this window is the host's.
//   keys      -> DirectInput (DIK = scan code, +0x80 for extended keys), key state (VK), and WM_KEYDOWN/WM_KEYUP/
//                WM_CHAR to the guest main window (the engine's MainWndProc queues them for the client shell)
//   mouse     -> WM_MOUSEMOVE / button / wheel messages in guest screen coordinates (cshell's menu cursor), and
//                raw input motion/buttons/wheel to DirectInput (gameplay mouse look)
//   close     -> WM_QUIT for the guest main loop
// AVP2_HEADLESS=1 opens no window (automated runs); AVP2_SCALE=n sets the window scale (default 2 if it fits).
// Other platforms (Switch: libnx HID + deko3d) provide the same three rt_host_* functions.
#include "rt_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static HWND g_hw;
static uint32_t g_gw = 640, g_gh = 480;
static uint8_t g_dik_down[256], g_vk_down[256];

static HCURSOR g_cursors[64]; static int g_ncur = 1;  /* [0] = arrow */
static int g_cur_id = 0, g_cur_vis = 1;
static HCURSOR cur_handle(void) { return (g_cur_vis && g_cur_id >= 0 && g_cur_id < g_ncur) ? g_cursors[g_cur_id] : NULL; }
int rt_host_cursor_create(const uint8_t* res, uint32_t size)
{
    if (g_ncur >= 64) return 0;
    HICON h = CreateIconFromResourceEx((PBYTE)res, size, FALSE, 0x00030000, 0, 0, LR_DEFAULTCOLOR);
    if (!h) return 0;
    g_cursors[g_ncur] = (HCURSOR)h; return g_ncur++;
}
void rt_host_cursor_set(int id, int visible)
{
    g_cur_id = id; g_cur_vis = visible;
    if (!g_cursors[0]) g_cursors[0] = LoadCursor(NULL, IDC_ARROW);
    if (!g_hw) return;
    POINT p; RECT rc;                                                 /* apply now if the pointer is over our client area */
    if (GetCursorPos(&p) && ScreenToClient(g_hw, &p) && GetClientRect(g_hw, &rc) && PtInRect(&rc, p) && GetForegroundWindow() == g_hw)
        SetCursor(cur_handle());
}
static void release_all(void)       /* focus lost: nothing stays held */
{
    for (int i = 0; i < 256; ++i) {
        if (g_dik_down[i]) { g_dik_down[i] = 0; rt_input_key((uint32_t)i, 0); }
        if (g_vk_down[i]) { g_vk_down[i] = 0; rt_input_vk((uint32_t)i, 0); }
    }
    for (int b = 0; b < 4; ++b) rt_input_button(b, 0);
}
static LPARAM to_guest_xy(LPARAM lp)
{
    RECT rc; GetClientRect(g_hw, &rc);
    int cw = rc.right > 0 ? rc.right : 1, ch = rc.bottom > 0 ? rc.bottom : 1;
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
    x = x * (int)g_gw / cw; y = y * (int)g_gh / ch;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= (int)g_gw) x = (int)g_gw - 1;
    if (y >= (int)g_gh) y = (int)g_gh - 1;
    return MAKELPARAM(x, y);
}
static void key(uint32_t vk, LPARAM lp, int down)
{
    uint32_t dik = ((uint32_t)lp >> 16) & 0x7fu;
    if (((uint32_t)lp >> 24) & 1u) dik |= 0x80u;
    if (vk == VK_PAUSE) dik = 0xC5;                                   /* DIK_PAUSE */
    if (vk == VK_NUMLOCK) dik = 0x45;                                 /* DIK_NUMLOCK */
    if (dik) { g_dik_down[dik] = (uint8_t)down; rt_input_key(dik, down); }
    g_vk_down[vk & 255u] = (uint8_t)down; rt_input_vk(vk, down);
}
static LRESULT CALLBACK host_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_KEYDOWN: case WM_KEYUP:
        key((uint32_t)wp, lp, m == WM_KEYDOWN);
        rt_input_post_msg(m, (uint32_t)wp, (uint32_t)lp);
        return 0;
    case WM_SYSKEYDOWN: case WM_SYSKEYUP:                             /* Alt, F10, Alt+key: DirectInput sees them; Alt+F4 closes */
        key((uint32_t)wp, lp, m == WM_SYSKEYDOWN);
        break;
    case WM_CHAR:
        rt_input_post_msg(m, (uint32_t)wp, (uint32_t)lp);
        return 0;
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK:
        if (m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN || m == WM_MBUTTONDOWN) SetCapture(h);
        if (m == WM_LBUTTONUP || m == WM_RBUTTONUP || m == WM_MBUTTONUP) ReleaseCapture();
        if (m == WM_LBUTTONDOWN || m == WM_LBUTTONUP) rt_input_vk(VK_LBUTTON, m == WM_LBUTTONDOWN);
        if (m == WM_RBUTTONDOWN || m == WM_RBUTTONUP) rt_input_vk(VK_RBUTTON, m == WM_RBUTTONDOWN);
        if (m == WM_MBUTTONDOWN || m == WM_MBUTTONUP) rt_input_vk(VK_MBUTTON, m == WM_MBUTTONDOWN);
        rt_input_post_msg(m, (uint32_t)wp, (uint32_t)to_guest_xy(lp));
        return 0;
    case WM_MOUSEWHEEL:
        rt_input_post_msg(m, (uint32_t)wp, (uint32_t)lp);
        return 0;
    case WM_INPUT: {
        RAWINPUT ri; UINT sz = sizeof ri;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1 && ri.header.dwType == RIM_TYPEMOUSE) {
            const RAWMOUSE* r = &ri.data.mouse;
            if (!(r->usFlags & MOUSE_MOVE_ABSOLUTE) && (r->lLastX || r->lLastY)) rt_input_mouse((int)r->lLastX, (int)r->lLastY, 0);
            USHORT f = r->usButtonFlags;
            if (f & RI_MOUSE_WHEEL) rt_input_mouse(0, 0, (short)r->usButtonData);
            for (int b = 0; b < 4; ++b) {
                if (f & (1u << (2 * b))) rt_input_button(b, 1);
                if (f & (2u << (2 * b))) rt_input_button(b, 0);
            }
        }
        break;
    }
    case WM_KILLFOCUS: release_all(); break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { if (!g_cursors[0]) g_cursors[0] = LoadCursor(NULL, IDC_ARROW); SetCursor(cur_handle()); return TRUE; }  /* the guest cursor (SetCursor/ShowCursor) */
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
    case WM_CLOSE: fprintf(stderr, "[host] window closed: WM_QUIT to the game\n"); rt_input_post_msg(0x0012u /* WM_QUIT */, 0, 0); return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

int rt_host_window_open(uint32_t w, uint32_t h)
{
    const char* e = getenv("AVP2_HEADLESS");
    if (e && *e && *e != '0') return 0;
    g_gw = w ? w : 640; g_gh = h ? h : 480;
    int scale = 1;
    e = getenv("AVP2_SCALE");
    if (e && atoi(e) > 0) scale = atoi(e);
    else if (GetSystemMetrics(SM_CYSCREEN) >= (int)g_gh * 2 + 120 && GetSystemMetrics(SM_CXSCREEN) >= (int)g_gw * 2) scale = 2;
    RECT rc = { 0, 0, (LONG)(g_gw * (uint32_t)scale), (LONG)(g_gh * (uint32_t)scale) };
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRect(&rc, style, FALSE);
    if (g_hw) {                                                       /* renderer re-initialised: just resize */
        SetWindowPos(g_hw, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER);
        return 1;
    }
    HINSTANCE hi = GetModuleHandleA(NULL);
    WNDCLASSA wc; ZeroMemory(&wc, sizeof wc);
    wc.lpfnWndProc = host_proc; wc.hInstance = hi; wc.lpszClassName = "AVP2RecompHost";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassA(&wc);
    g_hw = CreateWindowExA(0, wc.lpszClassName, "Aliens vs Predator 2 (recompiled)", style, CW_USEDEFAULT, CW_USEDEFAULT,
                           rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, hi, NULL);
    if (!g_hw) return 0;
    RAWINPUTDEVICE rid = { 1, 2, 0, g_hw };                           /* generic desktop / mouse */
    RegisterRawInputDevices(&rid, 1, sizeof rid);
    ShowWindow(g_hw, SW_SHOWNORMAL); UpdateWindow(g_hw); SetForegroundWindow(g_hw);
    return 1;
}
void rt_host_present(const uint32_t* argb, uint32_t w, uint32_t h, uint32_t pitch_px)
{
    if (!g_hw || !argb) return;
    RECT rc; GetClientRect(g_hw, &rc);
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = (LONG)pitch_px; bi.bmiHeader.biHeight = -(LONG)h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(g_hw);
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, (int)w, (int)h, argb, &bi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(g_hw, dc);
}
void rt_host_pump(void)
{
    if (!g_hw) return;
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
}

/* ---- sound output: waveOut, 4 buffers of 20 ms; headless runs mix at the same pace without a device ---- */
#include <mmsystem.h>
#define AU_N 4
#define AU_FR (RT_AUDIO_RATE / 50)
static HANDLE g_auth, g_auev; static HWAVEOUT g_auo; static volatile LONG g_austop; static WAVEHDR g_auh[AU_N]; static int16_t g_aub[AU_N][AU_FR * 2];
static DWORD WINAPI audio_thread(void* a)
{
    (void)a;
    if (!g_auo) { DWORD t0 = timeGetTime(), k = 0; while (!g_austop) { rt_audio_mix(g_aub[0], AU_FR); ++k; int d = (int)(t0 + k * 20u - timeGetTime()); if (d > 0) Sleep((DWORD)d); } return 0; }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!g_austop) {
        for (int i = 0; i < AU_N; ++i) if (g_auh[i].dwFlags & WHDR_DONE) { rt_audio_mix(g_aub[i], AU_FR); g_auh[i].dwFlags &= ~WHDR_DONE; waveOutWrite(g_auo, &g_auh[i], sizeof g_auh[i]); }
        WaitForSingleObject(g_auev, 100);
    }
    return 0;
}
int rt_host_audio_start(void)
{
    const char* e = getenv("AVP2_HEADLESS");
    if (!(e && *e && *e != '0')) {
        WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, RT_AUDIO_RATE, RT_AUDIO_RATE * 4, 4, 16, 0 };
        g_auev = CreateEventA(NULL, FALSE, FALSE, NULL);
        if (waveOutOpen(&g_auo, WAVE_MAPPER, &f, (DWORD_PTR)g_auev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) { g_auo = NULL; return 0; }
        for (int i = 0; i < AU_N; ++i) { g_auh[i].lpData = (LPSTR)g_aub[i]; g_auh[i].dwBufferLength = sizeof g_aub[i]; waveOutPrepareHeader(g_auo, &g_auh[i], sizeof g_auh[i]); g_auh[i].dwFlags |= WHDR_DONE; }
    }
    g_auth = CreateThread(NULL, 1u << 20, audio_thread, NULL, 0, NULL);
    return g_auth != NULL;
}
void rt_host_audio_stop(void)
{
    if (!g_auth) return;
    g_austop = 1; if (g_auev) SetEvent(g_auev); WaitForSingleObject(g_auth, 1000); CloseHandle(g_auth); g_auth = NULL;
    if (g_auo) { waveOutReset(g_auo); waveOutClose(g_auo); g_auo = NULL; }
}
const uint8_t* rt_host_font(int bold, size_t* size, int* is_bold)
{
    char p[300]; UINT n = GetWindowsDirectoryA(p, 260); if (!n || n > 260) return NULL;
    strcat(p, bold ? "\\Fonts\\arialbd.ttf" : "\\Fonts\\arial.ttf");
    FILE* f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long l = ftell(f); rewind(f); uint8_t* m = l > 0 ? (uint8_t*)malloc((size_t)l) : NULL;
    if (m && fread(m, 1, (size_t)l, f) == (size_t)l) { *size = (size_t)l; *is_bold = bold; } else { free(m); m = NULL; }
    fclose(f); return m;
}
#else
int rt_host_window_open(uint32_t w, uint32_t h) { (void)w; (void)h; return 0; }
void rt_host_present(const uint32_t* argb, uint32_t w, uint32_t h, uint32_t pitch_px) { (void)argb; (void)w; (void)h; (void)pitch_px; }
void rt_host_pump(void) {}
int rt_host_cursor_create(const uint8_t* res, uint32_t size) { (void)res; (void)size; return 0; }
void rt_host_cursor_set(int id, int visible) { (void)id; (void)visible; }
int rt_host_audio_start(void) { return 0; }
const uint8_t* rt_host_font(int bold, size_t* size, int* is_bold) { (void)bold; (void)size; (void)is_bold; return NULL; }
void rt_host_audio_stop(void) {}
#endif
