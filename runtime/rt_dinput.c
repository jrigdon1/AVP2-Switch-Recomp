// Fake DirectInput 7 (ANSI): an IDirectInputA object that enumerates a system keyboard and a system mouse, and
// IDirectInputDevice7A objects for them that behave like idle devices (state all zero, no buffered events).
// The COM objects live in guest memory; their vtables point at host functions registered with
// rt_register_hostfn, so guest code calls them like any other import. Input from a real source (libnx HID on
// Switch, the host keyboard/mouse in a windowed build) is fed in later through the same objects.
// Engine usage (kernel/sys/win/input.cpp): DirectInputCreate(0x700), EnumDevices, CreateDevice(GUID_SysKeyboard /
// GUID_SysMouse), QueryInterface(IID_IDirectInputDevice2A), SetCooperativeLevel, SetDataFormat, EnumObjects
// (bindings look objects up by name, GUID, offset or "##<instance>"), Get/SetProperty(BUFFERSIZE, RANGE),
// Acquire/Unacquire, GetDeviceState, GetDeviceData, Poll, Release.
#include "rt.h"

#define DI_OK 0u
#define DI_NOEFFECT 1u
#define E_NOINTERFACE 0x80004002u
#define E_NOTIMPL 0x80004001u                      /* also DIERR_UNSUPPORTED */
#define DIERR_INVALIDPARAM 0x80070057u
#define DIERR_NOTACQUIRED 0x8007000Cu
#define DIERR_ACQUIRED 0x800700AAu
#define DIERR_NOTBUFFERED 0x80040207u
#define DIERR_DEVICENOTREG 0x80040154u
#define DIERR_OBJECTNOTFOUND 0x80070002u
#define DIERR_NOTINITIALIZED 0x80070015u

#define DIDFT_RELAXIS 0x01u
#define DIDFT_PSHBUTTON 0x04u
#define DIDFT_INST(n) ((uint32_t)(n) << 8)
#define DIDEVTYPE_MOUSE 2u
#define DIDEVTYPE_KEYBOARD 3u

typedef struct { uint8_t b[16]; } Guid;
/* {Data1, Data2, Data3, Data4[8]} laid out little-endian, as in memory */
#define DIGUID(d1, d2, d3, b0, b1, b2, b3, b4, b5, b6, b7) { { (d1) & 255, ((d1) >> 8) & 255, ((d1) >> 16) & 255, ((uint32_t)(d1) >> 24) & 255, \
    (d2) & 255, ((d2) >> 8) & 255, (d3) & 255, ((d3) >> 8) & 255, b0, b1, b2, b3, b4, b5, b6, b7 } }
static const Guid G_SysMouse    = DIGUID(0x6F1D2B60u, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid G_SysKeyboard = DIGUID(0x6F1D2B61u, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid G_XAxis       = DIGUID(0xA36D02E0u, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid G_YAxis       = DIGUID(0xA36D02E1u, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid G_ZAxis       = DIGUID(0xA36D02E2u, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid G_Button      = DIGUID(0xA36D02F0u, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid G_Key         = DIGUID(0x55728220u, 0xD33C, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid IID_Unknown   = DIGUID(0x00000000u, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
static const Guid IID_DevA      = DIGUID(0x5944E680u, 0xC92E, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid IID_Dev2A     = DIGUID(0x5944E682u, 0xC92E, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid IID_Dev7A     = DIGUID(0x57D7C6BCu, 0x2356, 0x11D3, 0x8E, 0x9D, 0x00, 0xC0, 0x4F, 0x68, 0x44, 0xAE);
static const Guid IID_DIA       = DIGUID(0x89521360u, 0xAA8A, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid IID_DI2A      = DIGUID(0x5944E662u, 0xAA8A, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
static const Guid IID_DI7A      = DIGUID(0x9A4CB684u, 0x236D, 0x11D3, 0x8E, 0x9D, 0x00, 0xC0, 0x4F, 0x68, 0x44, 0xAE);
static int guid_at(uint32_t a, const Guid* g) { return a && !memcmp(g_mem + a, g->b, 16); }
static void put_guid(uint32_t a, const Guid* g) { memcpy(g_mem + a, g->b, 16); }

/* ---------------- the device objects (what a Windows XP system keyboard/mouse reports) ---------------- */
typedef struct { const Guid* guid; uint32_t ofs, type; const char* name; } DevObj;
static const DevObj g_mouse_objs[] = {
    { &G_XAxis, 0, DIDFT_RELAXIS | DIDFT_INST(0), "X-axis" }, { &G_YAxis, 4, DIDFT_RELAXIS | DIDFT_INST(1), "Y-axis" },
    { &G_ZAxis, 8, DIDFT_RELAXIS | DIDFT_INST(2), "Wheel" },
    { &G_Button, 12, DIDFT_PSHBUTTON | DIDFT_INST(3), "Button 0" }, { &G_Button, 13, DIDFT_PSHBUTTON | DIDFT_INST(4), "Button 1" },
    { &G_Button, 14, DIDFT_PSHBUTTON | DIDFT_INST(5), "Button 2" }, { &G_Button, 15, DIDFT_PSHBUTTON | DIDFT_INST(6), "Button 3" },
};
/* keyboard: one push button per DIK_ scan code; offset and instance are the scan code */
static const char* const g_key_names[256] = {
    [0x01] = "Esc", [0x02] = "1", [0x03] = "2", [0x04] = "3", [0x05] = "4", [0x06] = "5", [0x07] = "6", [0x08] = "7", [0x09] = "8",
    [0x0A] = "9", [0x0B] = "0", [0x0C] = "-", [0x0D] = "=", [0x0E] = "Backspace", [0x0F] = "Tab",
    [0x10] = "Q", [0x11] = "W", [0x12] = "E", [0x13] = "R", [0x14] = "T", [0x15] = "Y", [0x16] = "U", [0x17] = "I", [0x18] = "O",
    [0x19] = "P", [0x1A] = "[", [0x1B] = "]", [0x1C] = "Enter", [0x1D] = "Ctrl",
    [0x1E] = "A", [0x1F] = "S", [0x20] = "D", [0x21] = "F", [0x22] = "G", [0x23] = "H", [0x24] = "J", [0x25] = "K", [0x26] = "L",
    [0x27] = ";", [0x28] = "'", [0x29] = "`", [0x2A] = "Shift", [0x2B] = "\\",
    [0x2C] = "Z", [0x2D] = "X", [0x2E] = "C", [0x2F] = "V", [0x30] = "B", [0x31] = "N", [0x32] = "M", [0x33] = ",", [0x34] = ".",
    [0x35] = "/", [0x36] = "Right Shift", [0x37] = "Num *", [0x38] = "Alt", [0x39] = "Space", [0x3A] = "Caps Lock",
    [0x3B] = "F1", [0x3C] = "F2", [0x3D] = "F3", [0x3E] = "F4", [0x3F] = "F5", [0x40] = "F6", [0x41] = "F7", [0x42] = "F8",
    [0x43] = "F9", [0x44] = "F10", [0x45] = "Pause", [0x46] = "Scroll Lock",
    [0x47] = "Num 7", [0x48] = "Num 8", [0x49] = "Num 9", [0x4A] = "Num -", [0x4B] = "Num 4", [0x4C] = "Num 5", [0x4D] = "Num 6",
    [0x4E] = "Num +", [0x4F] = "Num 1", [0x50] = "Num 2", [0x51] = "Num 3", [0x52] = "Num 0", [0x53] = "Num Del",
    [0x56] = "<", [0x57] = "F11", [0x58] = "F12",
    [0x9C] = "Num Enter", [0x9D] = "Right Ctrl", [0xB5] = "Num /", [0xB7] = "Prnt Scrn", [0xB8] = "Right Alt", [0xC5] = "Num Lock",
    [0xC7] = "Home", [0xC8] = "Up", [0xC9] = "Page Up", [0xCB] = "Left", [0xCD] = "Right", [0xCF] = "End", [0xD0] = "Down",
    [0xD1] = "Page Down", [0xD2] = "Insert", [0xD3] = "Delete", [0xDB] = "Left Windows", [0xDC] = "Right Windows", [0xDD] = "Application",
};
/* n-th object of a device kind (0 keyboard, 1 mouse); returns 0 past the end */
static int dev_obj(uint32_t kind, uint32_t n, DevObj* out)
{
    if (kind == 1) { if (n >= sizeof g_mouse_objs / sizeof g_mouse_objs[0]) return 0; *out = g_mouse_objs[n]; return 1; }
    for (uint32_t sc = 0, k = 0; sc < 256; ++sc)
        if (g_key_names[sc] && k++ == n) { out->guid = &G_Key; out->ofs = sc; out->type = DIDFT_PSHBUTTON | DIDFT_INST(sc); out->name = g_key_names[sc]; return 1; }
    return 0;
}

/* DIDEVICEOBJECTINSTANCEA (316 bytes in DirectX 5+; the first 292 are the DirectX 3 layout) */
static void put_obj_instance(uint32_t p, const DevObj* o, uint32_t size)
{
    if (size < 292 || size > 316) size = 316;
    memset(g_mem + p, 0, size);
    ST32(p, size); put_guid(p + 4, o->guid); ST32(p + 20, o->ofs); ST32(p + 24, o->type);
    ST32(p + 28, (o->type & DIDFT_RELAXIS) ? 0x100u : 0u);                       /* DIDOI_ASPECTPOSITION for axes */
    snprintf((char*)g_mem + p + 32, 260, "%s", o->name);
}
/* DIDEVICEINSTANCEA (580 bytes in DirectX 5+, 324 in DirectX 3) */
static void put_dev_instance(uint32_t p, uint32_t kind, uint32_t size)
{
    if (size != 324 && size != 580) size = 580;
    memset(g_mem + p, 0, size);
    const Guid* g = kind ? &G_SysMouse : &G_SysKeyboard;
    ST32(p, size); put_guid(p + 4, g); put_guid(p + 20, g);
    ST32(p + 36, kind ? (DIDEVTYPE_MOUSE | (2u << 8)) : (DIDEVTYPE_KEYBOARD | (4u << 8)));   /* traditional mouse / enhanced keyboard */
    snprintf((char*)g_mem + p + 40, 260, "%s", kind ? "Mouse" : "Keyboard");
    snprintf((char*)g_mem + p + 300, 260, "%s", kind ? "Mouse" : "Keyboard");
}

/* ---------------- COM plumbing ---------------- */
/* object layout in guest memory: +0 vtable, +4 refcount, +8 kind, +12 acquired, +16 buffer size, +20 format set, +24 data size */
#define O_VT 0
#define O_REF 4
#define O_KIND 8
#define O_ACQ 12
#define O_BUF 16
#define O_FMT 20
#define O_DSIZE 24
#define OBJ_SIZE 32
static uint32_t g_vt_di, g_vt_dev;                        /* guest vtables, built on the first DirectInputCreateA */
static uint32_t g_scratch;                                /* guest buffers handed to enumeration callbacks */
#define THIS IARG(c, 0)
#define M(name) static uint32_t m_##name(CPU* c)
static uint32_t notimpl(CPU* c, const char* what) { (void)c; fprintf(stderr, "[dinput] %s is not implemented (returns E_NOTIMPL)\n", what); return E_NOTIMPL; }
static void ds_free(uint32_t obj);
static uint32_t release(uint32_t o) { uint32_t r = LD32(o + O_REF) - 1u; ST32(o + O_REF, r); if (!r) { ds_free(o); ST32(o + O_VT, 0); rt_free(o); } return r; }
M(AddRef) { uint32_t r = LD32(THIS + O_REF) + 1u; ST32(THIS + O_REF, r); return r; }
M(Release) { return release(THIS); }


/* ---------------- live device state (fed by the platform layer through rt_input_*) ----------------
   The engine's data format (SetDataFormat) says where each device object goes in its state block / which offset
   its buffered events carry: map[] translates a device object (keyed by its native offset: scan code for keys,
   0/4/8 axes and 12..15 buttons for the mouse) to that format offset. */
#define MAXDEV 16
#define QCAP 512
#define DI_BUFFEROVERFLOW 1u
typedef struct { uint32_t ofs, data, ts, seq; } DiEvent;
typedef struct { uint32_t obj, kind; int32_t map[256]; int32_t acc[3]; DiEvent q[QCAP]; uint32_t qh, qn, overflow; } DevState;
static DevState g_ds[MAXDEV];
static uint8_t g_keydown[256], g_btndown[4];
static uint32_t g_seq;
static DevState* ds_get(uint32_t obj)
{
    for (int i = 0; i < MAXDEV; ++i) if (g_ds[i].obj == obj) return &g_ds[i];
    return NULL;
}
static void ds_new(uint32_t obj, uint32_t kind)
{
    for (int i = 0; i < MAXDEV; ++i) if (!g_ds[i].obj) {
        memset(&g_ds[i], 0, sizeof g_ds[i]); g_ds[i].obj = obj; g_ds[i].kind = kind;
        for (int k = 0; k < 256; ++k) g_ds[i].map[k] = -1;
        return;
    }
    fprintf(stderr, "[dinput] more than %d devices: device 0x%08x gets no input\n", MAXDEV, obj);
}
static void ds_free(uint32_t obj) { DevState* d = ds_get(obj); if (d) d->obj = 0; }
static void ds_push(DevState* d, uint32_t nat, uint32_t data)
{
    if (!LD32(d->obj + 12) || d->map[nat] < 0) { static int nn; if (nn++ < 20 && getenv("AVP2_DI_LOG")) fprintf(stderr, "[dinput] %s event %u dropped (%s)\n", d->kind ? "mouse" : "keyboard", nat, !LD32(d->obj + 12) ? "not acquired" : "not in data format"); }
    if (!LD32(d->obj + 12) || d->map[nat] < 0) return;                 /* not acquired / object not in the data format */
    uint32_t cap = LD32(d->obj + 16); if (cap > QCAP) cap = QCAP;
    if (d->qn >= cap) { d->overflow = 1; return; }
    DiEvent* e = &d->q[(d->qh + d->qn++) % QCAP];
    e->ofs = (uint32_t)d->map[nat]; e->data = data; e->ts = (uint32_t)(rt_now_us() / 1000u); e->seq = ++g_seq;
}
void rt_input_key(uint32_t dik, int down)
{
    dik &= 255u; if (g_keydown[dik] == (down ? 1 : 0)) return;          /* autorepeat makes no DirectInput events */
    g_keydown[dik] = down ? 1 : 0;
    for (int i = 0; i < MAXDEV; ++i) if (g_ds[i].obj && g_ds[i].kind == 0) ds_push(&g_ds[i], dik, down ? 0x80u : 0u);
}
void rt_input_mouse(int dx, int dy, int dz)
{
    int v[3] = { dx, dy, dz };
    for (int i = 0; i < MAXDEV; ++i) if (g_ds[i].obj && g_ds[i].kind == 1)
        for (int a = 0; a < 3; ++a) if (v[a]) { g_ds[i].acc[a] += v[a]; ds_push(&g_ds[i], 4u * (uint32_t)a, (uint32_t)v[a]); }
}
void rt_input_button(int b, int down)
{
    if (b < 0 || b > 3 || g_btndown[b] == (down ? 1 : 0)) return;
    g_btndown[b] = down ? 1 : 0;
    for (int i = 0; i < MAXDEV; ++i) if (g_ds[i].obj && g_ds[i].kind == 1) ds_push(&g_ds[i], 12u + (uint32_t)b, down ? 0x80u : 0u);
}
/* SetDataFormat: match each DIOBJECTDATAFORMAT {pguid, dwOfs, dwType, dwFlags} to the first unused device object with
   the same GUID (if given), a type in the type mask and the same instance (unless DIDFT_ANYINSTANCE) */
static void ds_set_format(DevState* d, uint32_t df)
{
    d->qh = d->qn = 0; d->overflow = 0;              /* a new data format starts with an empty buffer (as in DirectInput) */
    uint8_t used[256] = { 0 };
    for (int k = 0; k < 256; ++k) d->map[k] = -1;
    uint32_t n = LD32(df + 16), rg = LD32(df + 20);
    for (uint32_t i = 0; i < n && rg; ++i) {
        uint32_t e = rg + 16u * i, pg = LD32(e), ofs = LD32(e + 4), type = LD32(e + 8);
        uint32_t cls = type & 0xffu, inst = (type >> 8) & 0xffffu;
        DevObj o;
        for (uint32_t k = 0; dev_obj(d->kind, k, &o); ++k) {
            if (used[o.ofs & 255u]) continue;
            if (cls && !(cls & o.type)) continue;
            if (inst != 0xffffu && inst != ((o.type >> 8) & 0xffffu)) continue;
            if (pg && !guid_at(pg, o.guid)) continue;
            used[o.ofs & 255u] = 1; d->map[o.ofs & 255u] = (int32_t)ofs; break;
        }
    }
    if (getenv("AVP2_DI_LOG")) { int m = 0; for (int k = 0; k < 256; ++k) if (d->map[k] >= 0) ++m; fprintf(stderr, "[dinput] SetDataFormat %s: %u objects asked, %d matched (first type 0x%x)\n", d->kind ? "mouse" : "keyboard", n, m, n && rg ? LD32(rg + 8) : 0); }
}
/* IDirectInputA / 2A / 7A */
static uint32_t new_device(uint32_t kind)
{
    uint32_t o = rt_malloc(OBJ_SIZE); memset(g_mem + o, 0, OBJ_SIZE);
    ST32(o + O_VT, g_vt_dev); ST32(o + O_REF, 1); ST32(o + O_KIND, kind);
    ds_new(o, kind);
    return o;
}
static int device_kind(uint32_t pguid) { return guid_at(pguid, &G_SysKeyboard) ? 0 : guid_at(pguid, &G_SysMouse) ? 1 : -1; }
M(DI_QueryInterface)
{
    uint32_t riid = IARG(c, 1), ppv = IARG(c, 2);
    if (!ppv) return DIERR_INVALIDPARAM;
    if (guid_at(riid, &IID_Unknown) || guid_at(riid, &IID_DIA) || guid_at(riid, &IID_DI2A) || guid_at(riid, &IID_DI7A)) { ST32(ppv, THIS); m_AddRef(c); return DI_OK; }
    ST32(ppv, 0); return E_NOINTERFACE;
}
M(DI_CreateDevice)       /* (this, rguid, lplpDevice, pUnkOuter) */
{
    int kind = device_kind(IARG(c, 1)); uint32_t pp = IARG(c, 2);
    if (!pp) return DIERR_INVALIDPARAM;
    if (kind < 0) { ST32(pp, 0); return DIERR_DEVICENOTREG; }
    ST32(pp, new_device((uint32_t)kind));
    return DI_OK;
}
M(DI_EnumDevices)        /* (this, dwDevType, callback, pvRef, flags): callbacks are BOOL CALLBACK(LPCDIDEVICEINSTANCEA, LPVOID) */
{
    uint32_t type = IARG(c, 1) & 0xffu, cb = IARG(c, 2), ref = IARG(c, 3);
    if (!cb) return DIERR_INVALIDPARAM;
    uint32_t inst = g_scratch;
    static const uint32_t order[2] = { 1, 0 };                                  /* the mouse enumerates first, like on Windows */
    for (int i = 0; i < 2; ++i) {
        uint32_t kind = order[i], dt = kind ? DIDEVTYPE_MOUSE : DIDEVTYPE_KEYBOARD;
        if (type && type != dt) continue;
        put_dev_instance(inst, kind, 580);
        uint32_t args[2] = { inst, ref };
        if (rt_guest_call(c, cb, args, 2) == 0) break;                          /* DIENUM_STOP */
    }
    return DI_OK;
}
M(DI_GetDeviceStatus) { return device_kind(IARG(c, 1)) >= 0 ? DI_OK : DIERR_DEVICENOTREG; }
M(DI_RunControlPanel) { return notimpl(c, "IDirectInput::RunControlPanel"); }
M(DI_Initialize) { (void)c; return DI_OK; }
M(DI_FindDevice) { return notimpl(c, "IDirectInput2::FindDevice"); }
M(DI_CreateDeviceEx)     /* (this, rguid, riid, pp, outer) */
{
    int kind = device_kind(IARG(c, 1)); uint32_t pp = IARG(c, 3);
    if (!pp) return DIERR_INVALIDPARAM;
    if (kind < 0) { ST32(pp, 0); return DIERR_DEVICENOTREG; }
    ST32(pp, new_device((uint32_t)kind)); return DI_OK;
}

/* IDirectInputDevice7A */
#define KIND LD32(THIS + O_KIND)
M(D_QueryInterface)
{
    uint32_t riid = IARG(c, 1), ppv = IARG(c, 2);
    if (!ppv) return DIERR_INVALIDPARAM;
    if (guid_at(riid, &IID_Unknown) || guid_at(riid, &IID_DevA) || guid_at(riid, &IID_Dev2A) || guid_at(riid, &IID_Dev7A)) { ST32(ppv, THIS); m_AddRef(c); return DI_OK; }
    ST32(ppv, 0); return E_NOINTERFACE;
}
M(D_GetCapabilities)     /* DIDEVCAPS: dwSize, dwFlags, dwDevType, dwAxes, dwButtons, dwPOVs (+5 DWORDs in DirectX 5) */
{
    uint32_t p = IARG(c, 1); if (!p) return DIERR_INVALIDPARAM;
    uint32_t sz = LD32(p); if (sz != 24 && sz != 44) return DIERR_INVALIDPARAM;
    memset(g_mem + p + 4, 0, sz - 4);
    uint32_t nkeys = 0; DevObj o; while (dev_obj(0, nkeys, &o)) ++nkeys;
    ST32(p + 4, 1u);                                                             /* DIDC_ATTACHED */
    ST32(p + 8, KIND ? (DIDEVTYPE_MOUSE | (2u << 8)) : (DIDEVTYPE_KEYBOARD | (4u << 8)));
    ST32(p + 12, KIND ? 3u : 0u); ST32(p + 16, KIND ? 4u : nkeys);
    return DI_OK;
}
M(D_EnumObjects)         /* (this, callback, pvRef, dwFlags): BOOL CALLBACK(LPCDIDEVICEOBJECTINSTANCEA, LPVOID) */
{
    uint32_t cb = IARG(c, 1), ref = IARG(c, 2), mask = IARG(c, 3) & 0xffu;
    if (!cb) return DIERR_INVALIDPARAM;
    uint32_t inst = g_scratch + 1024u; DevObj o;
    for (uint32_t n = 0; dev_obj(KIND, n, &o); ++n) {
        if (mask && !(o.type & mask)) continue;
        put_obj_instance(inst, &o, 316);
        uint32_t args[2] = { inst, ref };
        if (rt_guest_call(c, cb, args, 2) == 0) break;
    }
    return DI_OK;
}
static int find_obj(uint32_t kind, uint32_t obj, uint32_t how, DevObj* out)  /* DIPH_BYOFFSET = 1, DIPH_BYID = 2 */
{
    for (uint32_t n = 0; dev_obj(kind, n, out); ++n)
        if ((how == 1 && out->ofs == obj) || (how == 2 && (out->type & 0x00ffffffu) == (obj & 0x00ffffffu))) return 1;
    return 0;
}
M(D_GetProperty)         /* (this, rguidProp, DIPROPHEADER*): predefined properties are small integers, not pointers */
{
    uint32_t prop = IARG(c, 1), ph = IARG(c, 2);
    if (!ph) return DIERR_INVALIDPARAM;
    uint32_t obj = LD32(ph + 8), how = LD32(ph + 12); DevObj o;
    if (how != 0 && !find_obj(KIND, obj, how, &o)) return DIERR_OBJECTNOTFOUND;
    switch (prop) {
    case 1: ST32(ph + 16, LD32(THIS + O_BUF)); return DI_OK;                    /* DIPROP_BUFFERSIZE */
    case 2: ST32(ph + 16, 1u); return DI_OK;                                     /* DIPROP_AXISMODE: relative */
    case 3: ST32(ph + 16, (how && o.guid == &G_ZAxis) ? 120u : 1u); return DI_OK; /* DIPROP_GRANULARITY */
    default: return E_NOTIMPL;                                                   /* DIPROP_RANGE etc.: unsupported on mouse/keyboard */
    }
}
M(D_SetProperty)
{
    uint32_t prop = IARG(c, 1), ph = IARG(c, 2);
    if (!ph) return DIERR_INVALIDPARAM;
    if (prop == 1) { if (LD32(THIS + O_ACQ)) return DIERR_ACQUIRED; ST32(THIS + O_BUF, LD32(ph + 16)); }
    return DI_OK;
}
static int di_log(void) { static int v = -1; if (v < 0) { const char* e = getenv("AVP2_DI_LOG"); v = e && *e && *e != '0'; } return v; }
static uint32_t g_dilog_n;
#define DILOG(...) do { if (di_log() && g_dilog_n < 20000) { ++g_dilog_n; fprintf(stderr, "[dinput] " __VA_ARGS__); } } while (0)
M(D_Acquire)
{
    { DevState* d = ds_get(THIS); DILOG("Acquire %s (fmt %u, buffer %u)\n", d ? (d->kind ? "mouse" : "keyboard") : "?", LD32(THIS + O_FMT), LD32(THIS + O_BUF)); }
    if (!LD32(THIS + O_FMT)) return DIERR_INVALIDPARAM;                          /* no data format yet */
    if (LD32(THIS + O_ACQ)) return DI_NOEFFECT;
    ST32(THIS + O_ACQ, 1); return DI_OK;
}
M(D_Unacquire) { DevState* d = ds_get(THIS); if (d) { d->qh = d->qn = 0; d->overflow = 0; }  /* unacquiring discards buffered data */ DILOG("Unacquire %s\n", d ? (d->kind ? "mouse" : "keyboard") : "?"); if (!LD32(THIS + O_ACQ)) return DI_NOEFFECT; ST32(THIS + O_ACQ, 0); return DI_OK; }
M(D_GetDeviceState)      /* (this, cbData, lpvData): buttons 0x80 when down, relative axes = motion since the last call */
{
    uint32_t n = IARG(c, 1), p = IARG(c, 2);
    if (!LD32(THIS + O_ACQ)) return DIERR_NOTACQUIRED;
    if (!p || n != LD32(THIS + O_DSIZE)) return DIERR_INVALIDPARAM;
    memset(g_mem + p, 0, n);
    DevState* d = ds_get(THIS); if (!d) return DI_OK;
    for (uint32_t k = 0; k < 256; ++k) {
        int32_t o = d->map[k]; if (o < 0 || (uint32_t)o >= n) continue;
        if (d->kind == 0) ST8(p + (uint32_t)o, g_keydown[k] ? 0x80u : 0u);
        else if (k < 12) { if ((uint32_t)o + 4u <= n) ST32(p + (uint32_t)o, (uint32_t)d->acc[k / 4]); }
        else if (k < 16) ST8(p + (uint32_t)o, g_btndown[k - 12] ? 0x80u : 0u);
    }
    { int any = 0; for (uint32_t k = 0; k < n; ++k) if (LD8(p + k)) any = 1; if (any) DILOG("GetDeviceState %s: something set\n", d->kind ? "mouse" : "keyboard"); }
    d->acc[0] = d->acc[1] = d->acc[2] = 0;
    return DI_OK;
}
M(D_GetDeviceData)       /* (this, cbObjectData, rgdod, pdwInOut, flags): DIDEVICEOBJECTDATA {dwOfs, dwData, dwTimeStamp, dwSequence} */
{
    uint32_t cb = IARG(c, 1), out = IARG(c, 2), pn = IARG(c, 3), peek = IARG(c, 4) & 1u;
    if (!pn || (out && cb < 16)) return DIERR_INVALIDPARAM;
    if (!LD32(THIS + O_ACQ)) return DIERR_NOTACQUIRED;
    if (!LD32(THIS + O_BUF)) return DIERR_NOTBUFFERED;
    DevState* d = ds_get(THIS);
    if (!d) { ST32(pn, 0); return DI_OK; }
    uint32_t want = LD32(pn), n = want < d->qn ? want : d->qn;
    for (uint32_t i = 0; out && i < n; ++i) {
        const DiEvent* e = &d->q[(d->qh + i) % QCAP]; uint32_t a = out + cb * i;
        memset(g_mem + a, 0, cb); ST32(a, e->ofs); ST32(a + 4, e->data); ST32(a + 8, e->ts); ST32(a + 12, e->seq);
    }
    if (!peek) { d->qh = (d->qh + n) % QCAP; d->qn -= n; }
    if (n) DILOG("GetDeviceData %s: %u events (first ofs %u data 0x%x)%s\n", d->kind ? "mouse" : "keyboard", n, d->q[(d->qh + QCAP - (peek ? 0 : n)) % QCAP].ofs, d->q[(d->qh + QCAP - (peek ? 0 : n)) % QCAP].data, peek ? " peek" : "");
    ST32(pn, n);
    uint32_t ov = d->overflow; if (!peek) d->overflow = 0;
    return ov ? DI_BUFFEROVERFLOW : DI_OK;
}
M(D_SetDataFormat)       /* DIDATAFORMAT: dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs, rgodf */
{
    uint32_t df = IARG(c, 1);
    if (!df || LD32(df) != 24 || LD32(df + 4) != 16) return DIERR_INVALIDPARAM;
    if (LD32(THIS + O_ACQ)) return DIERR_ACQUIRED;
    ST32(THIS + O_FMT, 1); ST32(THIS + O_DSIZE, LD32(df + 12));
    DevState* d = ds_get(THIS); if (d) ds_set_format(d, df);
    return DI_OK;
}
M(D_SetEventNotification) { (void)c; return DI_OK; }
M(D_SetCooperativeLevel) { (void)c; return DI_OK; }
M(D_GetObjectInfo)       /* (this, DIDEVICEOBJECTINSTANCEA*, dwObj, dwHow) */
{
    uint32_t p = IARG(c, 1); DevObj o;
    if (!p) return DIERR_INVALIDPARAM;
    if (!find_obj(KIND, IARG(c, 2), IARG(c, 3), &o)) return DIERR_OBJECTNOTFOUND;
    put_obj_instance(p, &o, LD32(p)); return DI_OK;
}
M(D_GetDeviceInfo) { uint32_t p = IARG(c, 1); if (!p) return DIERR_INVALIDPARAM; put_dev_instance(p, KIND, LD32(p)); return DI_OK; }
M(D_RunControlPanel) { return notimpl(c, "IDirectInputDevice::RunControlPanel"); }
M(D_Initialize) { (void)c; return DI_OK; }
M(D_CreateEffect) { return notimpl(c, "IDirectInputDevice2::CreateEffect"); }
M(D_EnumEffects) { (void)c; return DI_OK; }                                     /* no force-feedback effects */
M(D_GetEffectInfo) { (void)c; return DIERR_DEVICENOTREG; }
M(D_GetForceFeedbackState) { return notimpl(c, "IDirectInputDevice2::GetForceFeedbackState"); }
M(D_SendForceFeedbackCommand) { return notimpl(c, "IDirectInputDevice2::SendForceFeedbackCommand"); }
M(D_EnumCreatedEffectObjects) { (void)c; return DI_OK; }
M(D_Escape) { return notimpl(c, "IDirectInputDevice2::Escape"); }
M(D_Poll) { return LD32(THIS + O_ACQ) ? DI_NOEFFECT : DIERR_NOTACQUIRED; }      /* keyboard and mouse need no polling */
M(D_SendDeviceData) { return notimpl(c, "IDirectInputDevice2::SendDeviceData"); }
M(D_EnumEffectsInFile) { (void)c; return DI_OK; }
M(D_WriteEffectToFile) { return notimpl(c, "IDirectInputDevice7::WriteEffectToFile"); }

typedef struct { const char* name; RtImpFn fn; uint32_t pop; } Method;
static const Method g_di_methods[] = {
    { "IDirectInputA::QueryInterface", m_DI_QueryInterface, 12 }, { "IDirectInputA::AddRef", m_AddRef, 4 }, { "IDirectInputA::Release", m_Release, 4 },
    { "IDirectInputA::CreateDevice", m_DI_CreateDevice, 16 }, { "IDirectInputA::EnumDevices", m_DI_EnumDevices, 20 },
    { "IDirectInputA::GetDeviceStatus", m_DI_GetDeviceStatus, 8 }, { "IDirectInputA::RunControlPanel", m_DI_RunControlPanel, 12 },
    { "IDirectInputA::Initialize", m_DI_Initialize, 12 }, { "IDirectInput2A::FindDevice", m_DI_FindDevice, 16 },
    { "IDirectInput7A::CreateDeviceEx", m_DI_CreateDeviceEx, 20 },
};
static const Method g_dev_methods[] = {
    { "IDirectInputDevice7A::QueryInterface", m_D_QueryInterface, 12 }, { "IDirectInputDevice7A::AddRef", m_AddRef, 4 },
    { "IDirectInputDevice7A::Release", m_Release, 4 }, { "IDirectInputDevice7A::GetCapabilities", m_D_GetCapabilities, 8 },
    { "IDirectInputDevice7A::EnumObjects", m_D_EnumObjects, 16 }, { "IDirectInputDevice7A::GetProperty", m_D_GetProperty, 12 },
    { "IDirectInputDevice7A::SetProperty", m_D_SetProperty, 12 }, { "IDirectInputDevice7A::Acquire", m_D_Acquire, 4 },
    { "IDirectInputDevice7A::Unacquire", m_D_Unacquire, 4 }, { "IDirectInputDevice7A::GetDeviceState", m_D_GetDeviceState, 12 },
    { "IDirectInputDevice7A::GetDeviceData", m_D_GetDeviceData, 20 }, { "IDirectInputDevice7A::SetDataFormat", m_D_SetDataFormat, 8 },
    { "IDirectInputDevice7A::SetEventNotification", m_D_SetEventNotification, 8 }, { "IDirectInputDevice7A::SetCooperativeLevel", m_D_SetCooperativeLevel, 12 },
    { "IDirectInputDevice7A::GetObjectInfo", m_D_GetObjectInfo, 16 }, { "IDirectInputDevice7A::GetDeviceInfo", m_D_GetDeviceInfo, 8 },
    { "IDirectInputDevice7A::RunControlPanel", m_D_RunControlPanel, 12 }, { "IDirectInputDevice7A::Initialize", m_D_Initialize, 16 },
    { "IDirectInputDevice7A::CreateEffect", m_D_CreateEffect, 20 }, { "IDirectInputDevice7A::EnumEffects", m_D_EnumEffects, 16 },
    { "IDirectInputDevice7A::GetEffectInfo", m_D_GetEffectInfo, 12 }, { "IDirectInputDevice7A::GetForceFeedbackState", m_D_GetForceFeedbackState, 8 },
    { "IDirectInputDevice7A::SendForceFeedbackCommand", m_D_SendForceFeedbackCommand, 8 },
    { "IDirectInputDevice7A::EnumCreatedEffectObjects", m_D_EnumCreatedEffectObjects, 16 }, { "IDirectInputDevice7A::Escape", m_D_Escape, 8 },
    { "IDirectInputDevice7A::Poll", m_D_Poll, 4 }, { "IDirectInputDevice7A::SendDeviceData", m_D_SendDeviceData, 20 },
    { "IDirectInputDevice7A::EnumEffectsInFile", m_D_EnumEffectsInFile, 20 }, { "IDirectInputDevice7A::WriteEffectToFile", m_D_WriteEffectToFile, 20 },
};
static uint32_t build_vtable(const Method* m, uint32_t n)
{
    uint32_t vt = rt_malloc(4u * n);
    for (uint32_t i = 0; i < n; ++i) { uint32_t a = rt_register_hostfn(m[i].name, m[i].fn, m[i].pop); if (!a) return 0; ST32(vt + 4u * i, a); }
    return vt;
}

/* DINPUT.dll!DirectInputCreateA(hinst, dwVersion, LPDIRECTINPUTA* ppDI, LPUNKNOWN punkOuter) */
uint32_t rt_DirectInputCreateA(CPU* c)
{
    uint32_t ver = IARG(c, 1), pp = IARG(c, 2);
    if (!pp) return DIERR_INVALIDPARAM;
    ST32(pp, 0);
    if (ver > 0x0700u) return 0x80070481u;                                      /* DIERR_BETADIRECTINPUTVERSION: newer than DirectX 7 */
    if (!g_vt_di) {
        g_vt_di = build_vtable(g_di_methods, sizeof g_di_methods / sizeof g_di_methods[0]);
        g_vt_dev = build_vtable(g_dev_methods, sizeof g_dev_methods / sizeof g_dev_methods[0]);
        g_scratch = rt_malloc(2048);
        if (!g_vt_di || !g_vt_dev || !g_scratch) { g_vt_di = 0; return DIERR_NOTINITIALIZED; }
    }
    uint32_t o = rt_malloc(OBJ_SIZE); memset(g_mem + o, 0, OBJ_SIZE);
    ST32(o + O_VT, g_vt_di); ST32(o + O_REF, 1);
    ST32(pp, o);
    return DI_OK;
}
