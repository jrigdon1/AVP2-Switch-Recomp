// Switch platform layer (the counterpart of runtime/rt_hostwin.c): the screen is a deko3d swapchain, input is the
// controller (libnx HID) turned into the keyboard and mouse the game expects, and the deko3d drawing backend
// (rt_deko3d.c) replaces the software rasterizer.
//
// Frames reach the screen two ways: a render target the GPU drew is blitted straight from its GPU image
// (rr_deko3d_show, no read-back); a CPU-only screen (2D blits before any 3D, AVP2_HOSTREN) is uploaded first
// (rt_host_present). Either way the picture is fitted into 1280x720 keeping its aspect.
//
// Controller: sdmc:/avp2/controller.txt (see load_controller); defaults, matching AVP2's default bindings:  left stick = W A S D (move / strafe), right stick = mouse look,
//   ZR = fire (mouse 1), ZL = alt fire (mouse 2), A = Enter, B = Esc, X = Space (jump), Y = R (reload),
//   L = E (activate), R = next weapon (wheel), L3 = Left Shift (duck), R3 = V (vision), D-pad = arrow keys,
//   + = Esc (menu), - = Tab (score), touch = V (vision).
#include <switch.h>
#include <deko3d.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include "rt_game.h"
#include "rt_host.h"
#include "rt_gpu.h"

extern const RrBackend rr_deko3d;
extern const RrBackend* rr_backend;
int rr_deko3d_init(DkDevice dev, DkQueue q, const char* shader_dir);
void rr_deko3d_stats(uint64_t* run_ns, uint64_t* wait_ns, uint32_t* flushes);
extern uint32_t rr_deko3d_nwait[4]; extern void rr_deko3d_log_readbacks(void);
extern int (*rr_deko3d_show)(const DkImage* img, uint32_t w, uint32_t h, int x0, int y0, int x1, int y1);

#define FB_W 1280
#define FB_H 720
#define CMD_SIZE (64u << 10)

static DkDevice g_dev; static DkQueue g_q; static DkSwapchain g_sc; static DkCmdBuf g_cb;
static DkMemBlock g_fbmem, g_cmdmem; static DkImage g_fb[3]; static int g_nfb = 3;
static DkMemBlock g_cpumem, g_cpustage; static DkImage g_cpuimg; static uint32_t g_cpuw, g_cpuh;   /* CPU screens */
static PadState g_pad;
void rt_rez_log(void);   /* rt_files.c */
static int g_slot; static DkFence g_fence[2]; static int g_inflight[2];   /* command memory halves (no wait per frame) */
void rt_prof_frame(void);
const RrBackend* rr_async_start(void); void rr_async_finish(void); extern uint64_t rr_async_wait; void rt_ahead_log(void);   /* rt_gputhread.c, rt_ahead.c */
static uint64_t g_t_screen;                                                 /* time waiting for a free screen image */

/* ---------------- screen ---------------- */
extern uint32_t rr_deko3d_nrun, rr_deko3d_nubo; extern int rr_deko3d_fast; uint64_t rr_deko3d_gpu_ns(void);
/* The menu pointer. cshell's menus take mouse messages, and some things in them cannot be reached with keys (a row of the server list). The game
   shows a cursor exactly while a menu is up (rt_host_cursor_set); then the right stick moves this pointer, ZR clicks, and a tap on the touch screen
   clicks where it lands. Drawn with clears of small rectangles over the finished picture, only while in use. */
static volatile int g_menu, g_ptr_on, g_ptr_x = FB_W / 2, g_ptr_y = FB_H / 2;    /* display pixels */
static volatile int g_view[8] = { 0, 0, FB_W, FB_H, 0, 0, FB_W, FB_H };          /* game screen rectangle x y w h -> display rectangle x y w h */
static void draw_pointer(void)
{
    static const uint8_t len[18] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 8, 5, 4, 3, 2 };   /* arrow: pixels per row */
    if (!g_menu || !g_ptr_on) return;
    int px = g_ptr_x, py = g_ptr_y;
    dkCmdBufBarrier(g_cb, DkBarrier_Full, 0);                                        /* after the copy engine's blit; menus only */
    for (int pass = 0; pass < 2; ++pass)
        for (int y = 0; y < 18; ++y) {
            int x0 = px + (pass ? 1 : 0), x1 = px + len[y] + (pass ? -1 : 1), yy = py + y + (pass ? 1 : 0);
            if (pass && (y >= 16 || len[y] < 3)) continue;
            if (x1 > FB_W) x1 = FB_W;
            if (x1 <= x0 || yy >= FB_H) continue;
            DkScissor sc = { (uint32_t)x0, (uint32_t)yy, (uint32_t)(x1 - x0), 1 };
            dkCmdBufSetScissors(g_cb, 0, &sc, 1);
            if (pass) dkCmdBufClearColorFloat(g_cb, 0, DkColorMask_RGBA, 0.55f, 0.85f, 1.f, 1.f);
            else dkCmdBufClearColorFloat(g_cb, 0, DkColorMask_RGBA, 0.f, 0.f, 0.f, 1.f);
        }
    DkScissor all = { 0, 0, FB_W, FB_H }; dkCmdBufSetScissors(g_cb, 0, &all, 1);
}
static void blit_to_screen(const DkImage* img, int x0, int y0, int x1, int y1)
{
    uint64_t t0 = armGetSystemTick();
    int slot = dkQueueAcquireImage(g_q, g_sc);
    g_t_screen += armGetSystemTick() - t0;
    DkImageView dv; dkImageViewDefaults(&dv, &g_fb[slot]);
    DkImageView const* dvp = &dv;
    dkCmdBufBindRenderTargets(g_cb, &dvp, 1, NULL);
    dkCmdBufClearColorFloat(g_cb, 0, DkColorMask_RGBA, 0.f, 0.f, 0.f, 1.f);
    uint32_t w = (uint32_t)(x1 - x0), h = (uint32_t)(y1 - y0);
    DkImageRect sr = { (uint32_t)x0, (uint32_t)y0, 0, w, h, 1 }, dr = { 0, 0, 0, FB_W, FB_H, 1 };
    if ((uint64_t)w * FB_H > (uint64_t)h * FB_W) { dr.height = h * FB_W / w; dr.y = (FB_H - dr.height) / 2; }
    else { dr.width = w * FB_H / h; dr.x = (FB_W - dr.width) / 2; }
    g_view[0] = x0; g_view[1] = y0; g_view[2] = (int)w; g_view[3] = (int)h; g_view[4] = (int)dr.x; g_view[5] = (int)dr.y; g_view[6] = (int)dr.width; g_view[7] = (int)dr.height;
    DkImageView sv; dkImageViewDefaults(&sv, img);
    dkCmdBufBarrier(g_cb, DkBarrier_Full, 0);
    dkCmdBufBlitImage(g_cb, &sv, &sr, &dv, &dr, (w == dr.width && h == dr.height) ? 0 : DkBlitFlag_FilterLinear, 0);
    draw_pointer();
    dkQueueSubmitCommands(g_q, dkCmdBufFinishList(g_cb));
    t0 = armGetSystemTick();
    dkQueuePresentImage(g_q, g_sc, slot);
    g_t_screen += armGetSystemTick() - t0;
    /* no wait for the GPU: the next frame records into the other half of the command memory */
    dkCmdBufSignalFence(g_cb, &g_fence[g_slot], true);   /* true: signal once all previous work has finished (false = when the command processor gets there, while late fragment warps still read this slot's ring data: random 4x8 garbage blocks on hardware) */
    dkQueueSubmitCommands(g_q, dkCmdBufFinishList(g_cb));
    dkQueueFlush(g_q);
    g_inflight[g_slot] = 1; g_slot ^= 1;
    t0 = armGetSystemTick();          /* this also waits for the screen: the GPU works on the previous picture only once its image is free */
    if (g_inflight[g_slot]) { dkFenceWait(&g_fence[g_slot], -1); g_inflight[g_slot] = 0; }
    g_t_screen += armGetSystemTick() - t0;
    dkCmdBufClear(g_cb); dkCmdBufAddMemory(g_cb, g_cmdmem, (uint32_t)g_slot * CMD_SIZE, CMD_SIZE);
    /* timing line every 100 frames: where a frame's time goes */
    static uint64_t tlast, aw0; static uint32_t nfr, frames;
    ++nfr; ++frames;
    static uint64_t tf, tmax; { uint64_t n = armGetSystemTick(); static uint64_t sc0;
      if (tf && n - tf > tmax) tmax = n - tf;
      if (tf && armTicksToNs(n - tf) > 80000000ull) fprintf(stderr, "[switch] long frame %u: %.0f ms, of which %.0f ms waiting for the screen, %.0f ms other\n", frames, (double)armTicksToNs(n - tf) / 1e6, (double)armTicksToNs(g_t_screen - sc0) / 1e6, (double)armTicksToNs(n - tf - (g_t_screen - sc0)) / 1e6);
      rt_prof_frame();
      tf = n; sc0 = nfr == 100 ? 0 : g_t_screen; }   /* the longest frame */
    if (nfr == 100) {
        uint64_t now = armGetSystemTick(), run, wait; uint32_t fl;
        rr_deko3d_stats(&run, &wait, &fl); uint64_t gpu = rr_deko3d_gpu_ns();
        if (tlast) {
            double tot = (double)armTicksToNs(now - tlast) / 1e6 / nfr, r = (double)run / 1e6 / nfr, w = (double)wait / 1e6 / nfr, sc = (double)armTicksToNs(g_t_screen) / 1e6 / nfr,
                   aw = rr_backend == &rr_deko3d ? -1 : (double)armTicksToNs(rr_async_wait - aw0) / 1e6 / nfr;   /* with the gpu thread, backend + waits run beside the game */
            fprintf(stderr, "[switch] frame %u: %.1f ms/frame (%.1f fps): gpu backend %.1f ms, waiting for gpu %.1f ms (drawing took the gpu %.1f ms), waiting for screen %.1f ms, game + draw recording %.1f ms (then waiting for the gpu thread %.1f ms), %.1f flushes (waits per 100 frames: readback %u, ring %u, evict %u, fence %u; longest frame %.0f ms; %u draw groups and %u setting blocks per frame)\n",
                    frames, tot, 1000.0 / tot, r, w, (double)gpu / 1e6 / nfr, sc, aw >= 0 ? tot - aw : tot - r - w - sc, aw >= 0 ? aw : 0.0, (double)fl / nfr, rr_deko3d_nwait[0], rr_deko3d_nwait[1], rr_deko3d_nwait[2], rr_deko3d_nwait[3], (double)armTicksToNs(tmax) / 1e6, rr_deko3d_nrun / nfr, rr_deko3d_nubo / nfr);
            rr_deko3d_log_readbacks(); rt_rez_log(); if (frames % 1000 == 0) rt_ahead_log();
            memset(rr_deko3d_nwait, 0, sizeof rr_deko3d_nwait);
        }
        tlast = now; aw0 = rr_async_wait; g_t_screen = 0; nfr = 0; tmax = 0; rr_deko3d_nrun = rr_deko3d_nubo = 0;
    }
}
static int show_gpu(const DkImage* img, uint32_t w, uint32_t h, int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)w || x1 <= x0) x1 = (int)w;
    if (y1 > (int)h || y1 <= y0) y1 = (int)h;
    blit_to_screen(img, x0, y0, x1, y1);
    return 1;
}
int rt_host_window_open(uint32_t w, uint32_t h) { (void)w; (void)h; return 1; }
void rt_host_present(const uint32_t* argb, uint32_t w, uint32_t h, uint32_t pitch_px)
{
    rr_async_finish();                               /* the gpu thread uses the same queue and command buffer */
    if (w != g_cpuw || h != g_cpuh) {                /* (re)make the image the CPU screen is uploaded into */
        dkQueueWaitIdle(g_q);
        if (g_cpumem) { dkMemBlockDestroy(g_cpumem); dkMemBlockDestroy(g_cpustage); }
        DkImageLayoutMaker lm; dkImageLayoutMakerDefaults(&lm, g_dev);
        lm.flags = DkImageFlags_Usage2DEngine; lm.format = DkImageFormat_BGRA8_Unorm; lm.dimensions[0] = w; lm.dimensions[1] = h;
        DkImageLayout lay; dkImageLayoutInitialize(&lay, &lm);
        uint32_t al = dkImageLayoutGetAlignment(&lay), sz = ((uint32_t)dkImageLayoutGetSize(&lay) + al - 1) & ~(al - 1);
        sz = (sz + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1);
        DkMemBlockMaker mm; dkMemBlockMakerDefaults(&mm, g_dev, sz); mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image; g_cpumem = dkMemBlockCreate(&mm);
        dkImageInitialize(&g_cpuimg, &lay, g_cpumem, 0);
        dkMemBlockMakerDefaults(&mm, g_dev, (4u * w * h + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1));
        mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached; g_cpustage = dkMemBlockCreate(&mm);
        g_cpuw = w; g_cpuh = h;
    }
    dkQueueWaitIdle(g_q);                            /* the GPU may still read the staging buffer (last CPU screen) */
    uint8_t* st = (uint8_t*)dkMemBlockGetCpuAddr(g_cpustage);
    for (uint32_t y = 0; y < h; ++y) memcpy(st + 4u * w * y, argb + (size_t)pitch_px * y, 4u * w);
    DkCopyBuf src = { dkMemBlockGetGpuAddr(g_cpustage), 0, 0 };
    DkImageView v; dkImageViewDefaults(&v, &g_cpuimg);
    DkImageRect r = { 0, 0, 0, w, h, 1 };
    dkCmdBufCopyBufferToImage(g_cb, &src, &v, &r, 0);
    blit_to_screen(&g_cpuimg, 0, 0, (int)w, (int)h);
}
int rt_host_cursor_create(const uint8_t* res, uint32_t size) { (void)res; (void)size; return 0; }
const uint8_t* rt_host_font(int bold, size_t* size, int* is_bold)   /* the console's shared font; there is no bold one (rt_font.c thickens it) */
{
    (void)bold; static PlFontData f; static int st;
    if (!st) { Result r = plInitialize(PlServiceType_User); if (R_SUCCEEDED(r)) r = plGetSharedFontByType(&f, PlSharedFontType_Standard); st = R_SUCCEEDED(r) ? 1 : -1; if (st < 0) fprintf(stderr, "[font] shared font: error 0x%x\n", r); }
    if (st < 0) return NULL;
    *size = f.size; *is_bold = 0; return (const uint8_t*)f.address;
}
void rt_host_cursor_set(int id, int visible)
{
    int m = visible && id >= 0;
    if (m != g_menu) { fprintf(stderr, "[pointer] menu %s\n", m ? "on" : "off"); g_ptr_on = 0; }
    g_menu = m;
}
static void pointer_msg(uint32_t msg, uint32_t wp)                      /* a mouse message at the pointer, in game screen pixels */
{
    int x = g_view[0] + (g_ptr_x - g_view[4]) * g_view[2] / g_view[6], y = g_view[1] + (g_ptr_y - g_view[5]) * g_view[3] / g_view[7];
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= g_view[0] + g_view[2]) x = g_view[0] + g_view[2] - 1;
    if (y >= g_view[1] + g_view[3]) y = g_view[1] + g_view[3] - 1;
    rt_input_post_msg(msg, wp, ((uint32_t)x & 0xffffu) | ((uint32_t)y << 16));
}
static int g_ptr_down;                                                   /* 0 up, 1 pressed with ZR, 2 with a finger */
static void pointer_press(int by) { if (g_ptr_down) return; g_ptr_down = by; rt_input_vk(1, 1); pointer_msg(0x0201u, 1); }
static void pointer_lift(void) { if (!g_ptr_down) return; g_ptr_down = 0; rt_input_vk(1, 0); pointer_msg(0x0202u, 0); }

/* ---------------- controller ---------------- */
/* sdmc:/avp2/controller.txt maps every button, left-stick direction and touch-screen zone to keys, mouse buttons or
   the wheel (written with the defaults below on first start; read at every start). Lines: NAME = key [, key ...].
   The right stick is always mouse look; LOOK_X / LOOK_Y set its speed (mouse counts per second at full tilt),
   STICK_DEADZONE the left stick's dead zone (0..32767). */
enum { IN_A, IN_B, IN_X, IN_Y, IN_L, IN_R, IN_ZL, IN_ZR, IN_PLUS, IN_MINUS, IN_L3, IN_R3, IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT,
       IN_LS_UP, IN_LS_DOWN, IN_LS_LEFT, IN_LS_RIGHT, IN_LS_LIGHT, IN_LS_FULL,IN_TOUCH, IN_TOUCH_TL, IN_TOUCH_TR, IN_TOUCH_BL, IN_TOUCH_BR, IN_TOUCH_CENTER, IN_N };
static const struct { const char* name; uint64_t button; const char* def; } g_in[IN_N] = {
    { "A", HidNpadButton_A, "enter" }, { "B", HidNpadButton_B, "esc" }, { "X", HidNpadButton_X, "space" }, { "Y", HidNpadButton_Y, "r" },
    { "L", HidNpadButton_L, "e" }, { "R", HidNpadButton_R, "wheeldown" }, { "ZL", HidNpadButton_ZL, "mouse2" }, { "ZR", HidNpadButton_ZR, "mouse1" },
    { "PLUS", HidNpadButton_Plus, "esc" }, { "MINUS", HidNpadButton_Minus, "tab" }, { "L3", HidNpadButton_StickL, "lshift" },
    { "R3", HidNpadButton_StickR, "v" }, { "DPAD_UP", HidNpadButton_Up, "up" }, { "DPAD_DOWN", HidNpadButton_Down, "down" },
    { "DPAD_LEFT", HidNpadButton_Left, "left" }, { "DPAD_RIGHT", HidNpadButton_Right, "right" },
    { "LSTICK_UP", 0, "w" }, { "LSTICK_DOWN", 0, "s" }, { "LSTICK_LEFT", 0, "a" }, { "LSTICK_RIGHT", 0, "d" },
    { "LSTICK_LIGHT", 0, "capslock" }, { "LSTICK_FULL", 0, "" },
    { "TOUCH", 0, "v" }, { "TOUCH_TOPLEFT", 0, "" }, { "TOUCH_TOPRIGHT", 0, "" }, { "TOUCH_BOTTOMLEFT", 0, "" },
    { "TOUCH_BOTTOMRIGHT", 0, "" }, { "TOUCH_CENTER", 0, "" },
};
enum { ACT_KEY, ACT_MOUSE, ACT_WHEEL };
typedef struct { uint8_t type; uint8_t mb; int16_t wheel; uint32_t vk, scan; } Act;
#define MAXACT 4
static Act g_act[IN_N][MAXACT]; static int g_nact[IN_N];
static float g_look_x = 1500.f, g_look_y = 1000.f; static int g_dead = 12000, g_walk = 26000;

static const struct { const char* n; uint32_t vk, scan; } g_keynames[] = {
    { "enter", 0x0D, 0x1C }, { "esc", 0x1B, 0x01 }, { "space", 0x20, 0x39 }, { "tab", 0x09, 0x0F }, { "backspace", 0x08, 0x0E },
    { "lshift", 0x10, 0x2A }, { "rshift", 0x10, 0x36 }, { "lctrl", 0x11, 0x1D }, { "rctrl", 0x11, 0x9D }, { "lalt", 0x12, 0x38 },
    { "ralt", 0x12, 0xB8 }, { "capslock", 0x14, 0x3A }, { "up", 0x26, 0xC8 }, { "down", 0x28, 0xD0 }, { "left", 0x25, 0xCB },
    { "right", 0x27, 0xCD }, { "home", 0x24, 0xC7 }, { "end", 0x23, 0xCF }, { "insert", 0x2D, 0xD2 }, { "delete", 0x2E, 0xD3 },
    { "pageup", 0x21, 0xC9 }, { "pagedown", 0x22, 0xD1 }, { "minus", 0xBD, 0x0C }, { "equals", 0xBB, 0x0D },
    { "lbracket", 0xDB, 0x1A }, { "rbracket", 0xDD, 0x1B }, { "semicolon", 0xBA, 0x27 }, { "apostrophe", 0xDE, 0x28 },
    { "grave", 0xC0, 0x29 }, { "backslash", 0xDC, 0x2B }, { "comma", 0xBC, 0x33 }, { "period", 0xBE, 0x34 }, { "slash", 0xBF, 0x35 },
    { "f1", 0x70, 0x3B }, { "f2", 0x71, 0x3C }, { "f3", 0x72, 0x3D }, { "f4", 0x73, 0x3E }, { "f5", 0x74, 0x3F }, { "f6", 0x75, 0x40 },
    { "f7", 0x76, 0x41 }, { "f8", 0x77, 0x42 }, { "f9", 0x78, 0x43 }, { "f10", 0x79, 0x44 }, { "f11", 0x7A, 0x57 }, { "f12", 0x7B, 0x58 },
};
static int parse_act(const char* s, size_t n, Act* a)
{
    char k[32]; if (!n || n >= sizeof k) return 0;
    for (size_t i = 0; i < n; ++i) k[i] = (char)tolower((unsigned char)s[i]); k[n] = 0;
    memset(a, 0, sizeof *a);
    if (!strcmp(k, "mouse1") || !strcmp(k, "mouse2") || !strcmp(k, "mouse3")) { a->type = ACT_MOUSE; a->mb = (uint8_t)(k[5] - '1'); return 1; }
    if (!strcmp(k, "wheelup")) { a->type = ACT_WHEEL; a->wheel = 120; return 1; }
    if (!strcmp(k, "wheeldown")) { a->type = ACT_WHEEL; a->wheel = -120; return 1; }
    a->type = ACT_KEY;
    for (size_t i = 0; i < sizeof g_keynames / sizeof g_keynames[0]; ++i) if (!strcmp(k, g_keynames[i].n)) { a->vk = g_keynames[i].vk; a->scan = g_keynames[i].scan; return 1; }
    static const char row[] = "qwertyuiop\0\0\0\0asdfghjkl\0\0\0\0\0zxcvbnm";                 /* DIK 0x10.. */
    if (n == 1 && k[0] >= 'a' && k[0] <= 'z') for (uint32_t i = 0; i < sizeof row - 1; ++i) if (row[i] == k[0]) { a->vk = (uint32_t)toupper(k[0]); a->scan = 0x10u + i; return 1; }
    if (n == 1 && k[0] >= '1' && k[0] <= '9') { a->vk = (uint32_t)k[0]; a->scan = 2u + (uint32_t)(k[0] - '1'); return 1; }
    if (n == 1 && k[0] == '0') { a->vk = '0'; a->scan = 0x0B; return 1; }
    unsigned d; if (sscanf(k, "dik:%u", &d) == 1 && d < 256) { a->vk = 0; a->scan = d; return 1; }   /* any DirectInput scan code */
    return 0;
}
static void set_binding(int in, const char* v)
{
    g_nact[in] = 0;
    while (*v) {
        while (*v == ' ' || *v == '\t' || *v == ',') ++v;
        size_t n = strcspn(v, " \t,\r\n#"); if (!n) break;
        Act a;
        if (!parse_act(v, n, &a)) fprintf(stderr, "[controller] %s: unknown key '%.*s'\n", g_in[in].name, (int)n, v);
        else if (g_nact[in] < MAXACT) g_act[in][g_nact[in]++] = a;
        v += n; if (*v == '#') break;
    }
}
static void load_controller(const char* path)
{
    for (int i = 0; i < IN_N; ++i) set_binding(i, g_in[i].def);
    FILE* f = fopen(path, "r");
    if (!f) {                                                          /* first start: write the defaults as a template */
        if ((f = fopen(path, "w")) != NULL) {
            fputs("# AVP2 controller mapping (read at start). NAME = key [, key ...]   (up to 4 keys; empty = nothing)\n"
                  "# Keys: a..z 0..9 enter esc space tab backspace lshift rshift lctrl rctrl lalt ralt capslock up down left right\n"
                  "#   home end insert delete pageup pagedown minus equals lbracket rbracket semicolon apostrophe grave backslash\n"
                  "#   comma period slash f1..f12, mouse1 mouse2 mouse3 wheelup wheeldown, dik:N (any DirectInput scan code).\n"
                  "# These are the keys the game sees: change what each key DOES in the game's Options > Controls.\n"
                  "# AVP2 defaults: W/S/A/D move, space jump, V vision (Predator: next vision mode), lshift duck (Alien: wall walk),\n"
                  "#   lctrl duck (Alien), e activate, r reload, g wall-walk toggle (Alien), 1..0 weapons, mouse1 fire, mouse2 alt fire.\n"
                  "# TOUCH = a touch anywhere on the screen not covered by a zone below; zones split the screen into quarters,\n"
                  "#   TOUCH_CENTER is the middle third. A zone with a key presses it in menus too; elsewhere a tap in a menu clicks.\n"
                  "#   The right stick is always mouse look.\n"
                  "# LSTICK_LIGHT is held while the left stick is pushed only part way (less than STICK_WALK), LSTICK_FULL\n"
                  "#   while pushed further. With RunLock on (AVP2's default: always run) the Run key, capslock, makes you walk.\n\n", f);
            for (int i = 0; i < IN_N; ++i) fprintf(f, "%-18s = %s\n", g_in[i].name, g_in[i].def);
            fputs("\nLOOK_X = 1500        # right stick: mouse counts per second at full tilt, sideways\nLOOK_Y = 1000        # up/down (negative = inverted)\nSTICK_DEADZONE = 12000\n"
                  "STICK_WALK = 26000    # left stick pushed less than this (0..32767) = LSTICK_LIGHT, further = LSTICK_FULL\n", f);
            fclose(f); fprintf(stderr, "[controller] wrote the default mapping to %s\n", path);
        }
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char* p = line; while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        char* eq = strchr(p, '='); if (!eq) continue;
        char* e = eq; while (e > p && (e[-1] == ' ' || e[-1] == '\t')) --e;
        size_t nl = (size_t)(e - p); const char* v = eq + 1;
        if (nl == 6 && !strncasecmp(p, "LOOK_X", 6)) { g_look_x = strtof(v, NULL); continue; }
        if (nl == 6 && !strncasecmp(p, "LOOK_Y", 6)) { g_look_y = strtof(v, NULL); continue; }
        if (nl == 14 && !strncasecmp(p, "STICK_DEADZONE", 14)) { g_dead = atoi(v); continue; }
        if (nl == 10 && !strncasecmp(p, "STICK_WALK", 10)) { g_walk = atoi(v); continue; }
        int in = -1;
        for (int i = 0; i < IN_N; ++i) if (strlen(g_in[i].name) == nl && !strncasecmp(p, g_in[i].name, nl)) in = i;
        if (in < 0) { fprintf(stderr, "[controller] unknown input '%.*s'\n", (int)nl, p); continue; }
        set_binding(in, v);
    }
    fclose(f);
    fprintf(stderr, "[controller] mapping read from %s\n", path);
}
/* several inputs may send the same key: count holders so releasing one keeps the key down while another holds it */
static uint8_t g_keyhold[256], g_mbhold[3];
static void act_do(const Act* a, int down)
{
    switch (a->type) {
    case ACT_KEY: {
        uint8_t* h = &g_keyhold[a->scan & 255u];
        if (down) { if ((*h)++ == 0) rt_input_keypress(a->vk, a->scan, 1); }
        else if (*h && --*h == 0) rt_input_keypress(a->vk, a->scan, 0);
        break; }
    case ACT_MOUSE: {
        uint8_t* h = &g_mbhold[a->mb]; static const uint32_t vk[3] = { 0x01, 0x02, 0x04 };
        if (down) { if ((*h)++ == 0) { rt_input_button(a->mb, 1); rt_input_vk(vk[a->mb], 1); } }
        else if (*h && --*h == 0) { rt_input_button(a->mb, 0); rt_input_vk(vk[a->mb], 0); }
        break; }
    case ACT_WHEEL: if (down) rt_input_mouse(0, 0, a->wheel); break;
    }
}
/* the console's on-screen keyboard; blocks until it is closed */
int rt_host_text(const char* title, const char* now, char* out, int max)
{
    SwkbdConfig k; Result r = swkbdCreate(&k, 0);
    if (R_FAILED(r)) { fprintf(stderr, "[text] keyboard: error 0x%x\n", r); return -1; }
    swkbdConfigMakePresetDefault(&k);
    swkbdConfigSetType(&k, SwkbdType_QWERTY);                            /* the game's fonts have no other letters */
    if (title[0]) { swkbdConfigSetHeaderText(&k, title); swkbdConfigSetGuideText(&k, title); }
    swkbdConfigSetInitialText(&k, now); swkbdConfigSetInitialCursorPos(&k, 1); swkbdConfigSetStringLenMax(&k, (u32)max);
    char t[512] = ""; r = swkbdShow(&k, t, sizeof t); swkbdClose(&k);
    if (R_FAILED(r)) { fprintf(stderr, "[text] keyboard closed (0x%x)\n", r); return 0; }
    snprintf(out, (size_t)max + 1, "%s", t); return 1;
}
/* the fingers on the screen. AVP2_TOUCH="frame:X/Y*frames,..." plays touches instead (tests) */
static int g_fown, g_fzone; static uint32_t g_fx, g_fy;     /* the finger: 0 none, 1 pointer, 2 zone g_fzone, 3 ignored until lifted */
static int touch_get(HidTouchScreenState* ts)
{
    extern uint32_t rr_frame; static const char* e; static int st; if (!st) { st = 1; e = getenv("AVP2_TOUCH"); }
    if (!e) {
        /* Reported 2026-12-14: touch dead on hardware, while the same code works with scripted touches. The console numbers its touch samples (also with no finger down);
           if the numbers stand still for a second, or the app got the focus back, touch is switched on again. The log says which, and where the first touches land. */
        static uint64_t num, tnum; static int focus = -1, nrestart, nlog, down; uint64_t t = armGetSystemTick();
        int n = (int)hidGetTouchScreenStates(ts, 1), fo = appletGetFocusState();
        if (n < 1) ts->count = 0;
        if (n > 0 && ts->sampling_number != num) { if (!num) fprintf(stderr, "[touch] the screen reports\n"); num = ts->sampling_number; tnum = t; }
        if (!tnum) tnum = t;
        int back = fo != focus && fo == AppletFocusState_InFocus && focus != -1; focus = fo;
        if (back || armTicksToNs(t - tnum) > 1000000000ull) {
            if (nrestart++ < 20) fprintf(stderr, "[touch] switched on again (%s; %d states, sample %llu)\n", back ? "focus is back" : "no reports", n, (unsigned long long)num);
            hidInitializeTouchScreen(); tnum = t;
        }
        int dn = n > 0 && ts->count > 0;
        if (dn && !down && nlog < 60) { ++nlog; fprintf(stderr, "[touch] finger at %u,%u, %s\n", ts->touches[0].x, ts->touches[0].y, rt_text_busy ? "text entry" : g_menu ? "menu" : "game"); }
        down = dn;
        return n;
    }
    for (const char* s = e; s && *s; s = strchr(s, ',') ? strchr(s, ',') + 1 : NULL) {
        unsigned f, x, y, n; if (sscanf(s, "%u:%u/%u*%u", &f, &x, &y, &n) == 4 && rr_frame >= f && rr_frame < f + n) { ts->count = 1; ts->touches[0].x = x; ts->touches[0].y = y; return 1; }
    }
    ts->count = 0; return 1;
}
static uint32_t g_held;                          /* bit per IN_*: what was pressed at the last pump */
static int g_quit;
void rt_host_pump(void)
{
    if (!appletMainLoop()) { if (!g_quit) { g_quit = 1; rt_input_post_msg(0x0012u, 0, 0); } return; }   /* WM_QUIT */
    padUpdate(&g_pad);
    {   /* input log: connection changes, and the first 300 button changes (sdmc:/avp2/avp2_log.txt) */
        static int was = -1, nlog; static uint64_t lastb; static uint32_t npump;
        int con = padIsConnected(&g_pad) ? 1 : 0; ++npump;
        if (con != was) { fprintf(stderr, "[pad] %s (style set 0x%x, attributes 0x%x) at pump %u\n", con ? "controller connected" : "no controller", (unsigned)padGetStyleSet(&g_pad), (unsigned)padGetAttributes(&g_pad), npump); was = con; }
        uint64_t bb = padGetButtons(&g_pad);
        if (bb != lastb && nlog < 300) { HidAnalogStickState sl = padGetStickPos(&g_pad, 0), sr = padGetStickPos(&g_pad, 1); fprintf(stderr, "[pad] buttons 0x%llx (sticks L %d,%d R %d,%d)\n", (unsigned long long)bb, sl.x, sl.y, sr.x, sr.y); ++nlog; }
        lastb = bb;
    }
    {   /* L3 + R3 together: dump the next frame's GPU input + result (sdmc:/avp2/rrdump_<frame>_<k>.rrd), for rendering bugs */
        extern volatile int rr_dump_request; static int was;
        uint64_t c = padGetButtons(&g_pad); int both = (c & HidNpadButton_StickL) && (c & HidNpadButton_StickR);
        if (both && !was) { rr_dump_request = 1; fprintf(stderr, "[dump] L3+R3: dumping the next frame\n"); }
        was = both;
    }
    uint64_t b = padGetButtons(&g_pad);
    HidAnalogStickState l = padGetStickPos(&g_pad, 0), r = padGetStickPos(&g_pad, 1);
    int busy = rt_text_busy;                                             /* the on-screen keyboard's text is on its way into a field */
    if (busy) { HidTouchScreenState ts = { 0 }; rt_text_held = b != 0 || (touch_get(&ts) && ts.count > 0); b = 0; memset(&l, 0, sizeof l); memset(&r, 0, sizeof r); }
    uint32_t now = 0;
    for (int i = 0; i < IN_N; ++i) if (g_in[i].button && (b & g_in[i].button)) now |= 1u << i;
    if (l.y > g_dead) now |= 1u << IN_LS_UP;
    if (l.y < -g_dead) now |= 1u << IN_LS_DOWN;
    if (l.x < -g_dead) now |= 1u << IN_LS_LEFT;
    if (l.x > g_dead) now |= 1u << IN_LS_RIGHT;
    if (now & ((1u << IN_LS_UP) | (1u << IN_LS_DOWN) | (1u << IN_LS_LEFT) | (1u << IN_LS_RIGHT))) {
        /* light or full push; a little hysteresis so the walk key doesn't flicker at the threshold */
        float m = sqrtf((float)l.x * l.x + (float)l.y * l.y);
        int full = (g_held & (1u << IN_LS_FULL)) ? m > g_walk - 1500 : m > g_walk + 1500;
        now |= 1u << (full ? IN_LS_FULL : IN_LS_LIGHT);
    }
    int menu = g_menu && !busy;
    {   /* touch. A finger keeps what it did when it landed until it is lifted: a zone that has keys presses them, in menus too
           (TOUCH_TOPLEFT ... TOUCH_CENTER); in a menu a zone without keys clicks at the finger (the pointer); in a level TOUCH */
        HidTouchScreenState ts = { 0 };
        int any = touch_get(&ts) && ts.count > 0;
        if (!any) g_fown = 0;
        else {
            g_fx = ts.touches[0].x; g_fy = ts.touches[0].y;
            if (!g_fown && !busy) {
                int z;
                if (g_fx >= 1280 / 3 && g_fx < 1280 * 2 / 3 && g_fy >= 720 / 3 && g_fy < 720 * 2 / 3) z = IN_TOUCH_CENTER;
                else z = g_fy < 360 ? (g_fx < 640 ? IN_TOUCH_TL : IN_TOUCH_TR) : (g_fx < 640 ? IN_TOUCH_BL : IN_TOUCH_BR);
                if (g_nact[z]) { g_fown = 2; g_fzone = z; }
                else if (menu) g_fown = 1;
                else { g_fown = 2; g_fzone = IN_TOUCH; }
                { static int n; static const char* zn[] = { "TOUCH", "TOUCH_TOPLEFT", "TOUCH_TOPRIGHT", "TOUCH_BOTTOMLEFT", "TOUCH_BOTTOMRIGHT", "TOUCH_CENTER" };
                  if (n++ < 60) fprintf(stderr, "[touch] %s\n", g_fown == 1 ? "click at the finger" : zn[g_fzone - IN_TOUCH]); }
            }
            if (g_fown == 1 && !menu) g_fown = 3;                          /* the finger that clicked "start" in a menu is not a game input */
        }
    }
    { static int t = -1; if (t < 0) { const char* e = getenv("AVP2_POINTER"); t = 0; if (e) { int x, y; if (sscanf(e, "%d/%d", &x, &y) == 2) { t = 1; g_ptr_x = x; g_ptr_y = y; } } } if (t && menu) g_ptr_on = 1; }   /* test: show the pointer there */
    if (menu) {
        if (g_fown == 1) {                                                 /* a finger on a spot whose zone maps to nothing clicks there */
            int x = (int)g_fx * FB_W / 1280, y = (int)g_fy * FB_H / 720;
            if (g_ptr_down != 2) { pointer_lift(); g_ptr_on = 0; g_ptr_x = x; g_ptr_y = y; pointer_msg(0x0200u, 0); pointer_press(2); }   /* a finger needs no arrow */
            else if (x != g_ptr_x || y != g_ptr_y) { g_ptr_x = x; g_ptr_y = y; pointer_msg(0x0200u, 1); }
        } else if (g_ptr_down == 2) pointer_lift();
        if (g_ptr_on && (now & (1u << IN_ZR))) { if (!(g_held & (1u << IN_ZR))) pointer_press(1); }
        else if (g_ptr_down == 1) pointer_lift();
        if (g_ptr_on) { now &= ~(1u << IN_ZR); if (b & HidNpadButton_ZR) now |= 1u << 31; }      /* bit 31: ZR is held for the pointer, not as its key */
    } else {
        pointer_lift();
        if ((g_held >> 31) && (b & HidNpadButton_ZR)) now = (now & ~(1u << IN_ZR)) | 1u << 31;   /* the click that started the game is not a shot */
    }
    if (g_fown == 2) now |= 1u << g_fzone;                                /* touch: the zone the finger landed in */
    uint32_t chg = now ^ g_held;
    for (int i = 0; i < IN_N; ++i)
        if (chg & (1u << i)) for (int k = 0; k < g_nact[i]; ++k) act_do(&g_act[i][k], (now >> i) & 1u);
    /* right stick: mouse motion per second of real time (so turning speed doesn't depend on the frame rate), with a
       quadratic response for fine aim */
    static u64 tprev; u64 tnow = armGetSystemTick();
    float dt = tprev ? (float)armTicksToNs(tnow - tprev) * 1e-9f : 0.f; tprev = tnow;
    if (dt > 0.25f) dt = 0.25f;
    float fx = 0.f, fy = 0.f;
    if (r.x > 3000 || r.x < -3000) { fx = (float)r.x / 32767.f; fx = fx * fabsf(fx) * g_look_x * dt; }
    if (r.y > 3000 || r.y < -3000) { fy = (float)r.y / 32767.f; fy = -fy * fabsf(fy) * g_look_y * dt; }
    static float ax, ay; ax += fx; ay += fy;
    int dx = (int)ax, dy = (int)ay; ax -= (float)dx; ay -= (float)dy;
    if (menu) {                                                          /* the pointer: about a second across the screen at full tilt */
        static float px, py;
        if (!g_ptr_on) { px = (float)g_ptr_x; py = (float)g_ptr_y; }
        float sx = (r.x > 5000 || r.x < -5000) ? (float)r.x / 32767.f : 0.f, sy = (r.y > 5000 || r.y < -5000) ? (float)r.y / -32767.f : 0.f;
        if (sx != 0.f || sy != 0.f) {
            px += sx * fabsf(sx) * 1100.f * dt; py += sy * fabsf(sy) * 1100.f * dt;
            if (px < 0.f) px = 0.f;
            if (py < 0.f) py = 0.f;
            if (px > FB_W - 2.f) px = FB_W - 2.f;
            if (py > FB_H - 2.f) py = FB_H - 2.f;
            g_ptr_x = (int)px; g_ptr_y = (int)py; g_ptr_on = 1; pointer_msg(0x0200u, g_ptr_down ? 1u : 0u);
        } else if (chg & now & ((1u << IN_UP) | (1u << IN_DOWN) | (1u << IN_LEFT) | (1u << IN_RIGHT))) g_ptr_on = 0;   /* back to the D-pad */
    }
    if (dx || dy) rt_input_mouse(dx, dy, 0);
    g_held = now;
}

/* ---------------- start-up ---------------- */
int rt_switch_init(void)
{
    DkDeviceMaker dm; dkDeviceMakerDefaults(&dm); g_dev = dkDeviceCreate(&dm);
    DkImageLayoutMaker lm; dkImageLayoutMakerDefaults(&lm, g_dev);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine;
    lm.format = DkImageFormat_RGBA8_Unorm; lm.dimensions[0] = FB_W; lm.dimensions[1] = FB_H;
    DkImageLayout lay; dkImageLayoutInitialize(&lay, &lm);
    uint32_t al = dkImageLayoutGetAlignment(&lay), sz = ((uint32_t)dkImageLayoutGetSize(&lay) + al - 1) & ~(al - 1);
    /* three images: with two, a frame that just misses a refresh makes the next one wait for a whole refresh */
    { const char* e = getenv("AVP2_BUFFERS"); if (e && *e == '2') g_nfb = 2; fprintf(stderr, "[switch] %d screen buffers\n", g_nfb); }
    DkMemBlockMaker mm; dkMemBlockMakerDefaults(&mm, g_dev, ((uint32_t)g_nfb * sz + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1));
    mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image; g_fbmem = dkMemBlockCreate(&mm);
    DkImage const* imgs[3];
    for (int i = 0; i < g_nfb; ++i) { dkImageInitialize(&g_fb[i], &lay, g_fbmem, (uint32_t)i * sz); imgs[i] = &g_fb[i]; }
    DkSwapchainMaker sm; dkSwapchainMakerDefaults(&sm, g_dev, nwindowGetDefault(), imgs, (uint32_t)g_nfb); g_sc = dkSwapchainCreate(&sm);
    DkQueueMaker qm; dkQueueMakerDefaults(&qm, g_dev); { const char* e = getenv("AVP2_ZCULL"); int off = e && *e == '0';   /* AVP2_ZCULL=0: without the GPU's coarse depth test (off 2026-12-11..12 while looking for the black spots; not their cause) */
      qm.flags = DkQueueFlags_Graphics | (off ? DkQueueFlags_DisableZcull : DkQueueFlags_EnableZcull); g_q = dkQueueCreate(&qm); fprintf(stderr, "[switch] zcull %s\n", off ? "off" : "on"); }
    dkMemBlockMakerDefaults(&mm, g_dev, 2u * CMD_SIZE); mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached; g_cmdmem = dkMemBlockCreate(&mm);
    DkCmdBufMaker cm; dkCmdBufMakerDefaults(&cm, g_dev); g_cb = dkCmdBufCreate(&cm);
    dkCmdBufAddMemory(g_cb, g_cmdmem, 0, CMD_SIZE);
    /* every player slot + handheld: a controller that came up as player 2..8 (or a lone Joy-Con) still counts */
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    padInitializeAny(&g_pad);
    hidInitializeTouchScreen();
    load_controller(GAME_DIR "/controller.txt");
    if (!rr_deko3d_init(g_dev, g_q, "romfs:/shaders")) return 0;
    { const char* e = getenv("AVP2_FASTSHADER"); rr_deko3d_fast = !(e && *e == '0'); fprintf(stderr, "[switch] fast shaders %s\n", rr_deko3d_fast ? "on" : "off"); }   /* AVP2_FASTSHADER=0: the general shader for everything. Passed the replay app on hardware 2026-12-12 */
    rr_deko3d_show = show_gpu;
    rr_backend = rr_async_start();
    return 1;
}
