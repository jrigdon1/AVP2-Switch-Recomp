// Fake DirectMusic 8 for the engine (kernel/sys/win/ltdirectmusic_impl.cpp): COM objects in guest memory whose vtables point at
// the host functions below (as rt_dinput.c does); the music itself is rt_music.c. The engine creates a performance, makes a
// port, loads styles and segments through its own loader (ltdirectmusicloader.cpp: CoCreateInstance, then IPersistStream::Load
// from a stream in the .rez files; a file that refers to another one gets it from that same loader) and plays segments. Its
// notification thread polls GetNotificationPMsg every 100 ms and queues the next segment when one is almost over.
// AVP2_NOMUSIC=1: no DirectMusic (the engine runs without music). AVP2_MUSLOG=1: log what is loaded and played.
#include "rt.h"
#include "rt_game.h"
#include "rt_music.h"

#define S_OK 0u
#define S_FALSE 1u
#define E_FAIL 0x80004005u
#define E_NOTIMPL 0x80004001u
#define E_NOINTERFACE 0x80004002u
#define E_POINTER 0x80004003u
#define REGDB_E_CLASSNOTREG 0x80040154u
#define DMUS_E_NOT_FOUND 0x88781161u

typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } Guid;                        /* little-endian, as in memory */
#define DMG(x) { x, 0xb39b, 0x11d1, { 0x87, 0x04, 0x00, 0x60, 0x08, 0x93, 0xb1, 0xbd } }    /* most DirectMusic ids differ only in the first part */
static const Guid CL_Performance = DMG(0xd2ac2881), CL_Segment = DMG(0xd2ac2882), CL_Style = DMG(0xd2ac288a), I_Band = DMG(0xd2ac28c0), I_Object = DMG(0xd2ac28b5), I_Style = DMG(0xd2ac28bd),
    I_Collection = DMG(0xd2ac287c), G_MasterVolume = DMG(0xd2ac28b1), G_NotifySegment = DMG(0xd2ac2899),
    CL_Band = { 0x79ba9e00, 0xb6ee, 0x11d1, { 0x86, 0xbe, 0x00, 0xc0, 0x4f, 0xbf, 0x8f, 0xef } }, CL_Collection = { 0x480ff4b0, 0x28b2, 0x11d1, { 0xbe, 0xf7, 0x00, 0xc0, 0x4f, 0xbf, 0x8f, 0xef } },
    I_Unknown = { 0, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } }, I_Persist = { 0x10c, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } }, I_PersistStream = { 0x109, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } },
    I_GetLoader = { 0x68a04844, 0xd13d, 0x11d1, { 0xaf, 0xa6, 0x00, 0xaa, 0x00, 0x24, 0xd8, 0xb6 } }, I_KsControl = { 0x28f54685, 0x06fd, 0x11d2, { 0xb2, 0x7a, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96 } },
    I_Perf = { 0x07d43d03, 0x6523, 0x11d2, { 0x87, 0x1d, 0x00, 0x60, 0x08, 0x93, 0xb1, 0xbd } }, I_Perf8 = { 0x679c4137, 0xc62e, 0x4147, { 0xb2, 0xb4, 0x9d, 0x56, 0x9a, 0xcb, 0x25, 0x4c } },
    I_Segment = { 0xf96029a2, 0x4282, 0x11d2, { 0x87, 0x17, 0x00, 0x60, 0x08, 0x93, 0xb1, 0xbd } }, I_Segment8 = { 0xc6784488, 0x41a3, 0x418f, { 0xaa, 0x15, 0xb3, 0x50, 0x93, 0xba, 0x42, 0xd4 } },
    I_State = { 0xa3afdcc7, 0xd3ee, 0x11d1, { 0xbc, 0x8d, 0x00, 0xa0, 0xc9, 0x22, 0xe6, 0xeb } }, I_State8 = { 0xa50e4730, 0x0ae4, 0x48a7, { 0x98, 0x39, 0xbc, 0x04, 0xbf, 0xe0, 0x77, 0x72 } },
    I_Style8 = { 0xfd24ad8a, 0xa260, 0x453d, { 0xbf, 0x50, 0x6f, 0x93, 0x84, 0xf7, 0x09, 0x85 } }, I_Music = { 0x6536115a, 0x7b2d, 0x11d2, { 0xba, 0x18, 0x00, 0x00, 0xf8, 0x75, 0xac, 0x12 } },
    I_Music8 = { 0x2d3629f7, 0x813d, 0x4939, { 0x85, 0x08, 0xf0, 0x5c, 0x6b, 0x75, 0xfd, 0x97 } }, I_Port = { 0x08f2d8c9, 0x37c2, 0x11d2, { 0xb9, 0xf9, 0x00, 0x00, 0xf8, 0x75, 0xac, 0x12 } },
    G_WavesReverb = { 0x04cb5622, 0x32e5, 0x11d2, { 0xaf, 0xa6, 0x00, 0xaa, 0x00, 0x24, 0xd8, 0xb6 } }, G_Effects = { 0xcda8d611, 0x684a, 0x11d2, { 0x87, 0x1e, 0x00, 0x60, 0x08, 0x93, 0xb1, 0xbd } };
static int guid_is(uint32_t a, const Guid* g) { return a && !memcmp(g_mem + a, g, 16); }

/* ---- guest objects: three interfaces {vtable, base address}, then reference count, kind, index into g_objs ---- */
enum { K_DLS = MK_DLS, K_STYLE = MK_STYLE, K_SEG = MK_SEG, K_BAND = MK_BAND, K_PERF, K_MUSIC, K_PORT, K_STATE, K_N };   /* the first four wrap an MObj */
enum { VT_OBJECT = K_N, VT_PERSIST, VT_KS, VT_N };
#define O_REF 24
#define O_KIND 28
#define O_IDX 32
#define O_A 36                          /* state: its segment; start time */
#define O_B 40
#define O_SIZE 48
static uint32_t g_vt[VT_N]; static MObj** g_objs; static uint32_t g_nobjs; static int g_mlog = -1;
static struct { int on; float p[4]; } g_rv = { 0, { 0, -10, 1000, 0.001f } };
static void reverb(void) { mus_set_reverb(g_rv.on, g_rv.p[0], g_rv.p[1], g_rv.p[2], g_rv.p[3]); }
static void ST64(uint32_t a, uint64_t v) { memcpy(g_mem + a, &v, 8); }
#define THIS LD32(IARG(c, 0) + 4u)
#define M(name) static uint32_t m_##name(CPU* c)
static MObj* obj_of(uint32_t base) { uint32_t k = LD32(base + O_KIND), i = LD32(base + O_IDX); return k <= K_BAND && i < g_nobjs ? g_objs[i] : NULL; }
static MObj* iface_obj(uint32_t p) { return p ? obj_of(LD32(p + 4)) : NULL; }
static uint32_t new_obj(int kind, MObj* m)                /* takes over the caller's reference to m */
{
    uint32_t o = rt_malloc(O_SIZE), i = 0; memset(g_mem + o, 0, O_SIZE);
    ST32(o, g_vt[kind]); ST32(o + 8, kind == K_PORT ? g_vt[VT_KS] : g_vt[VT_OBJECT]); ST32(o + 16, g_vt[VT_PERSIST]); for (int k = 0; k < 3; ++k) ST32(o + 8 * k + 4, o);
    ST32(o + O_REF, 1); ST32(o + O_KIND, kind);
    if (kind <= K_BAND) {
        for (i = 1; i < g_nobjs && (g_objs[i] || 0); ++i) {}
        if (i >= g_nobjs) { uint32_t n = g_nobjs ? 2 * g_nobjs : 256; g_objs = realloc(g_objs, n * sizeof *g_objs); memset(g_objs + g_nobjs, 0, (n - g_nobjs) * sizeof *g_objs); i = g_nobjs ? g_nobjs : 1; g_nobjs = n; }
        g_objs[i] = m ? m : (MObj*)calloc(1, sizeof(MObj)); if (!m) g_objs[i]->refs = 1;      /* an empty one until Load */
    }
    ST32(o + O_IDX, i); return o;
}
static uint32_t add_ref(uint32_t b) { uint32_t n = LD32(b + O_REF) + 1; ST32(b + O_REF, n); return n; }
static uint32_t release(uint32_t b)
{
    uint32_t n = LD32(b + O_REF); if (!n) return 0;
    ST32(b + O_REF, --n); if (n) return n;
    uint32_t k = LD32(b + O_KIND), i = LD32(b + O_IDX);
    if (k <= K_BAND) { mus_unref(g_objs[i]); g_objs[i] = NULL; }
    if (k == K_STATE && LD32(b + O_A)) release(LD32(b + O_A));
    if (k == K_PERF) mus_stop(NULL, NULL, 0);
    rt_free(b); return 0;
}
M(AddRef) { return add_ref(THIS); }
M(Release) { return release(THIS); }
M(QueryInterface)
{
    uint32_t b = THIS, id = IARG(c, 1), pp = IARG(c, 2), k = LD32(b + O_KIND), r = 0; if (!pp) return E_POINTER;
    static const Guid* const main_ids[K_N][2] = { [K_DLS] = { &I_Collection }, [K_STYLE] = { &I_Style, &I_Style8 }, [K_SEG] = { &I_Segment, &I_Segment8 }, [K_BAND] = { &I_Band }, [K_PERF] = { &I_Perf, &I_Perf8 },
        [K_MUSIC] = { &I_Music, &I_Music8 }, [K_PORT] = { &I_Port }, [K_STATE] = { &I_State, &I_State8 } };
    if (guid_is(id, &I_Unknown)) r = b;
    for (int i = 0; i < 2; ++i) if (main_ids[k][i] && guid_is(id, main_ids[k][i])) r = b;
    if (k <= K_BAND && guid_is(id, &I_Object)) r = b + 8;
    if (k <= K_BAND && (guid_is(id, &I_PersistStream) || guid_is(id, &I_Persist))) r = b + 16;
    if (k == K_PORT && guid_is(id, &I_KsControl)) r = b + 8;
    ST32(pp, r); if (!r) return E_NOINTERFACE;
    add_ref(b); return S_OK;
}
M(ok) { (void)c; return S_OK; }
M(notimpl)
{
    static uint32_t seen[64]; static int n; uint32_t site = LD32(c->r[4]); for (int i = 0; i < n; ++i) if (seen[i] == site) return E_NOTIMPL;
    if (n < 64) seen[n++] = site;
    fprintf(stderr, "[music]  a DirectMusic method that is not implemented was called (return address 0x%08x)\n", site); return E_NOTIMPL;
}

/* ---- loading ---- */
static int class_kind(uint32_t id) { return guid_is(id, &CL_Collection) ? K_DLS : guid_is(id, &CL_Style) ? K_STYLE : guid_is(id, &CL_Segment) ? K_SEG : guid_is(id, &CL_Band) ? K_BAND : 0; }
static const Guid* kind_class(uint32_t k) { return k == K_DLS ? &CL_Collection : k == K_STYLE ? &CL_Style : k == K_SEG ? &CL_Segment : &CL_Band; }
static uint32_t vcall(CPU* c, uint32_t obj, int slot, const uint32_t* a, int n)
{
    uint32_t args[8] = { obj }; for (int i = 0; i < n; ++i) args[i + 1] = a[i];
    return rt_guest_call(c, LD32(LD32(obj) + 4u * (uint32_t)slot), args, n + 1);
}
typedef struct { CPU* c; uint32_t loader; } LoadCtx;
static uint8_t g_pend[16]; static int g_pending;           /* the id under which a file refers to the one being loaded */
static MObj* resolve(void* ctx, const MRef* r, int kind)
{
    LoadCtx* l = ctx; if (!l->loader) return NULL;
    uint32_t d = rt_malloc(848 + 24); memset(g_mem + d, 0, 872); const Guid* iid = kind == MK_DLS ? &I_Collection : &I_Style;      /* DMUS_OBJECTDESC, iid, result */
    ST32(d, 848); ST32(d + 4, r->valid); memcpy(g_mem + d + 8, r->guid, 16); memcpy(g_mem + d + 24, r->cls, 16); memcpy(g_mem + d + 56, r->name, 128); memcpy(g_mem + d + 312, r->file, 520); memcpy(g_mem + d + 848, iid, 16);
    memcpy(g_pend, r->guid, 16); g_pending = 1;
    uint32_t hr = vcall(l->c, l->loader, 3, (uint32_t[]){ d, d + 848, d + 864 }, 3), p = LD32(d + 864); g_pending = 0; rt_free(d);   /* IDirectMusicLoader::GetObject */
    if (hr & 0x80000000u || !p) { char f[64]; int i = 0; for (; i < 63 && r->file[i]; ++i) f[i] = (char)r->file[i]; f[i] = 0; fprintf(stderr, "[music]  could not load '%s' (0x%08x)\n", f, hr); return NULL; }
    MObj* m = iface_obj(p); if (m) mus_ref(m);
    release(LD32(p + 4)); return m;
}
M(Load)                                  /* IPersistStream::Load(IStream*) */
{
    uint32_t b = THIS, st = IARG(c, 1), k = LD32(b + O_KIND), tmp, size, buf; uint8_t pend[16]; int pending = g_pending; memcpy(pend, g_pend, 16); g_pending = 0; if (!st || k > K_BAND) return E_POINTER;
    LoadCtx l = { c, 0 }; tmp = rt_malloc(32); memset(g_mem + tmp, 0, 32); memcpy(g_mem + tmp, &I_GetLoader, 16);
    if (vcall(c, st, 0, (uint32_t[]){ tmp, tmp + 16 }, 2) == 0 && LD32(tmp + 16)) { uint32_t gl = LD32(tmp + 16); ST32(tmp + 20, 0); if (vcall(c, gl, 3, (uint32_t[]){ tmp + 20 }, 1) == 0) l.loader = LD32(tmp + 20); vcall(c, gl, 2, NULL, 0); }
    uint32_t hr = vcall(c, st, 3, (uint32_t[]){ tmp, 8, tmp + 24 }, 3), ok = !(hr & 0x80000000u) && !memcmp(g_mem + tmp, "RIFF", 4); size = ok ? LD32(tmp + 4) : 0; hr = E_FAIL;
    if (ok && size >= 4 && size < (128u << 20) && (buf = rt_malloc(size + 8)) != 0) {
        memcpy(g_mem + buf, g_mem + tmp, 8);
        if (!(vcall(c, st, 3, (uint32_t[]){ buf + 8, size, tmp + 24 }, 3) & 0x80000000u)) {
            uint64_t t0 = rt_now_us(); MObj* m = mus_parse((int)k, g_mem + buf, size + 8, resolve, &l);
            if (m) {
                if (pending) { memcpy(m->guid, pend, 16); m->has_guid = 1; }               /* some banks carry another id than the one they are referred to by: the loader would load them again and again */
                uint32_t i = LD32(b + O_IDX); mus_unref(g_objs[i]); g_objs[i] = m; hr = S_OK;
                if (g_mlog > 0) fprintf(stderr, "[music]  loaded %s '%s', %u bytes, %.1f ms\n", k == K_DLS ? "bank" : k == K_STYLE ? "style" : k == K_SEG ? "segment" : "band", mus_name(m), size + 8, (double)(rt_now_us() - t0) / 1000.0);
            }
        }
        rt_free(buf);
    }
    if (l.loader) vcall(c, l.loader, 2, NULL, 0);
    rt_free(tmp); return hr;
}
M(GetClassID) { uint32_t p = IARG(c, 1); if (p) memcpy(g_mem + p, kind_class(LD32(THIS + O_KIND)), 16); return S_OK; }
M(IsDirty) { (void)c; return S_FALSE; }
M(GetDescriptor)
{
    uint32_t b = THIS, d = IARG(c, 1), v = 2; if (!d) return E_POINTER;
    MObj* m = obj_of(b); memcpy(g_mem + d + 24, kind_class(LD32(b + O_KIND)), 16);
    if (m && m->has_guid) { v |= 1; memcpy(g_mem + d + 8, m->guid, 16); }
    if (m && m->name[0]) { v |= 4; memcpy(g_mem + d + 56, m->name, 128); }
    ST32(d + 4, v); return S_OK;
}

/* ---- style, band, segment, state ---- */
static uint32_t give(uint32_t pp, int kind, MObj* m) { if (!pp) { if (m) mus_unref(m); return E_POINTER; } ST32(pp, m ? new_obj(kind, m) : 0); return m ? S_OK : DMUS_E_NOT_FOUND; }
static const uint16_t* wstr(uint32_t a, uint16_t* b) { int i = 0; if (a) for (; i < 63 && LD16(a + 2 * i); ++i) b[i] = LD16(a + 2 * i); b[i] = 0; return b; }
M(St_GetBand) { uint16_t n[64]; return give(IARG(c, 2), K_BAND, mus_style_band(obj_of(THIS), wstr(IARG(c, 1), n))); }
M(St_GetDefaultBand) { return give(IARG(c, 1), K_BAND, mus_style_band(obj_of(THIS), NULL)); }
M(St_GetMotif) { uint16_t n[64]; return give(IARG(c, 2), K_SEG, mus_style_motif(obj_of(THIS), wstr(IARG(c, 1), n))); }
M(Ba_CreateSegment) { return give(IARG(c, 1), K_SEG, mus_band_segment(obj_of(THIS))); }
static int is_seg(uint32_t b) { MObj* m = obj_of(b); return m && m->kind == MK_SEG; }
M(Se_GetLength) { if (!is_seg(THIS)) return E_FAIL; ST32(IARG(c, 1), mus_seg_length(obj_of(THIS))); return S_OK; }
M(Se_GetRepeats) { if (!is_seg(THIS)) return E_FAIL; ST32(IARG(c, 1), mus_seg_repeats(obj_of(THIS))); return S_OK; }
M(Se_SetRepeats) { if (!is_seg(THIS)) return E_FAIL; mus_seg_set_repeats(obj_of(THIS), IARG(c, 1)); return S_OK; }
M(Ss_GetSegment) { uint32_t s = LD32(THIS + O_A); ST32(IARG(c, 1), s); if (s) add_ref(s); return s ? S_OK : E_FAIL; }
M(Ss_GetStartTime) { ST32(IARG(c, 1), LD32(THIS + O_B)); return S_OK; }
M(zero_out) { if (IARG(c, 1)) ST32(IARG(c, 1), 0); return S_OK; }

/* ---- performance ---- */
M(Pe_Init)                               /* (IDirectMusic** , IDirectSound*, HWND) */
{
    uint32_t pp = IARG(c, 1); if (pp && !LD32(pp)) ST32(pp, new_obj(K_MUSIC, NULL));
    return S_OK;
}
M(Pe_PlaySegment)                        /* (segment, flags, start time 64-bit, IDirectMusicSegmentState**) */
{
    uint32_t sp = IARG(c, 1), pp = IARG(c, 5), at = 0; MObj* m = iface_obj(sp); if (pp) ST32(pp, 0);
    if (!m || m->kind != MK_SEG) return E_POINTER;
    uint32_t s = new_obj(K_STATE, NULL), sb = LD32(sp + 4); add_ref(sb); ST32(s + O_A, sb);      /* this reference is the performance's: dropped with the end or abort message */
    if (pp) { add_ref(s); ST32(pp, s); }
    mus_play(m, IARG(c, 2), (void*)(uintptr_t)s, &at); ST32(s + O_B, at); return S_OK;
}
M(Pe_Stop) { mus_stop(iface_obj(IARG(c, 1)), (void*)(uintptr_t)IARG(c, 2), IARG(c, 4)); return S_OK; }
M(Pe_IsPlaying) { return mus_playing(iface_obj(IARG(c, 1)), (void*)(uintptr_t)IARG(c, 2)) ? S_OK : S_FALSE; }
M(Pe_GetTime) { uint32_t r = IARG(c, 1), m = IARG(c, 2); if (r) ST64(r, rt_now_us() * 10u); if (m) ST32(m, mus_clock()); return S_OK; }
M(Pe_AllocPMsg) { uint32_t n = IARG(c, 1), p = rt_malloc(n < 64 ? 64 : n); memset(g_mem + p, 0, n < 64 ? 64 : n); ST32(p, n); ST32(IARG(c, 2), p); return S_OK; }
/* AVP2_MUSTEST="seconds:intensity,...": asks the engine's music manager for other intensities (seconds since the level's music
   started), as the game's triggers do; for tests, since the missions open with long cutscenes without score */
static uint32_t g_tmgr; static uint64_t g_tt0; static const char* g_tnext; static RtFn g_tchange;
static void test_hook(CPU* c) { const char* e = getenv("AVP2_MUSTEST"); if (!g_tmgr) { g_tt0 = rt_now_us(); g_tnext = e; } g_tmgr = c->r[1]; g_tchange(c); }
static void test_run(CPU* c)
{
    if (!g_tmgr || !g_tnext || !*g_tnext) return;
    char* q; double s = strtod(g_tnext, &q); if (*q != ':' || (double)(rt_now_us() - g_tt0) < s * 1e6) return;
    long n = strtol(q + 1, &q, 10); g_tnext = *q == ',' ? q + 1 : ""; fprintf(stderr, "[music]  test: intensity %ld\n", n);
    uint32_t a[2] = { (uint32_t)n, 1 }; CPU save = *c; c->r[1] = g_tmgr; rt_guest_call(c, GA_CHANGE_INTENSITY, a, 2); *c = save;                              /* 1 = LTDMEnactDefault: as the control file says */
}
#define PM_SIZE 88                       /* DMUS_NOTIFICATION_PMSG: rtTime @8, mtTime @16, dwType @40, punkUser @52, type id @56, option @72 */
M(Pe_GetNotificationPMsg)
{
    MNotify n; uint32_t pp = IARG(c, 1); if (!pp) return E_POINTER;
    if (g_tnext) test_run(c);
    ST32(pp, 0); if (!mus_notify(&n)) return S_FALSE;
    uint32_t p = rt_malloc(PM_SIZE), s = (uint32_t)(uintptr_t)n.user; memset(g_mem + p, 0, PM_SIZE); ST32(p, PM_SIZE); ST64(p + 8, rt_now_us() * 10u); ST32(p + 16, mus_clock());
    ST32(p + 40, 2); ST32(p + 52, s); if (s) add_ref(s);                                     /* 2 = DMUS_PMSGT_NOTIFICATION */
    memcpy(g_mem + p + 56, &G_NotifySegment, 16); ST32(p + 72, (uint32_t)n.option); ST32(pp, p); return S_OK;
}
M(Pe_FreePMsg)
{
    uint32_t p = IARG(c, 1); if (!p) return E_POINTER;
    uint32_t s = LD32(p + 52); if (LD32(p) == PM_SIZE && s && !memcmp(g_mem + p + 56, &G_NotifySegment, 16)) { uint32_t o = LD32(p + 72); release(s); if (o == 1 || o == 4) release(s); }
    rt_free(p); return S_OK;
}
M(Pe_SetGlobalParam) { if (guid_is(IARG(c, 1), &G_MasterVolume) && IARG(c, 2)) { int v = (int32_t)LD32(IARG(c, 2)); if (g_mlog > 0) fprintf(stderr, "[music]  volume %.2f dB\n", v / 100.0); mus_set_volume(v); } return S_OK; }
M(Pe_CloseDown) { (void)c; mus_stop(NULL, NULL, 0); return S_OK; }
M(Pe_PrepareTime) { if (IARG(c, 1)) ST32(IARG(c, 1), 1000); return S_OK; }

/* ---- IDirectMusic, port ---- */
M(Mu_CreatePort)                         /* (class, DMUS_PORTPARAMS*, IDirectMusicPort**, outer) */
{
    uint32_t p = IARG(c, 2), pp = IARG(c, 3); if (!pp) return E_POINTER;
    if (p && LD32(p) >= 28) { uint32_t v = LD32(p + 4); if (v & 1) mus_set_voices((int)LD32(p + 8)); if (v & 0x20) { g_rv.on = (int)(LD32(p + 24) & 1); reverb(); } }
    ST32(pp, new_obj(K_PORT, NULL)); return S_OK;
}
M(Ks_KsProperty)                         /* (KSPROPERTY {set id, id, flags}, size, data, size, bytes returned) */
{
    uint32_t k = IARG(c, 1), d = IARG(c, 3), n = IARG(c, 4), pn = IARG(c, 5); if (!k) return E_POINTER;
    uint32_t get = LD32(k + 20) & 1;
    if (guid_is(k, &G_Effects) && d && n >= 4) { if (get) ST32(d, (uint32_t)g_rv.on); else { g_rv.on = (int)(LD32(d) & 1); reverb(); } if (pn) ST32(pn, 4); }
    else if (guid_is(k, &G_WavesReverb) && d && n >= 16) {
        if (get) memcpy(g_mem + d, g_rv.p, 16);
        else { memcpy(g_rv.p, g_mem + d, 16); reverb(); if (g_mlog > 0) fprintf(stderr, "[music]  reverb %s: input %.1f dB, mix %.1f dB, %.0f ms, high notes %.3f\n", g_rv.on ? "on" : "off", g_rv.p[0], g_rv.p[1], g_rv.p[2], g_rv.p[3]); }
        if (pn) ST32(pn, 16);
    }
    else return E_NOTIMPL;
    return S_OK;
}

/* ---- vtables: {name, function (NULL = not implemented), arguments without `this`} ---- */
typedef struct { const char* name; RtImpFn fn; int args; } Meth;
#define UNK { "QueryInterface", m_QueryInterface, 2 }, { "AddRef", m_AddRef, 0 }, { "Release", m_Release, 0 }
#define N(name, args) { name, m_notimpl, args }
static const Meth t_dls[] = { UNK, N("GetInstrument", 2), N("EnumInstrument", 4) };
static const Meth t_style[] = { UNK, { "GetBand", m_St_GetBand, 2 }, N("EnumBand", 2), { "GetDefaultBand", m_St_GetDefaultBand, 1 }, N("EnumMotif", 2), { "GetMotif", m_St_GetMotif, 2 }, N("GetDefaultChordMap", 1),
    N("EnumChordMap", 2), N("GetChordMap", 2), N("GetTimeSignature", 1), N("GetEmbellishmentLength", 4), N("GetTempo", 1), N("EnumPattern", 3) };
static const Meth t_seg[] = { UNK, { "GetLength", m_Se_GetLength, 1 }, N("SetLength", 1), { "GetRepeats", m_Se_GetRepeats, 1 }, { "SetRepeats", m_Se_SetRepeats, 1 }, N("GetDefaultResolution", 1), N("SetDefaultResolution", 1),
    N("GetTrack", 4), N("GetTrackGroup", 2), N("InsertTrack", 2), N("RemoveTrack", 1), N("InitPlay", 3), N("GetGraph", 1), N("SetGraph", 1), { "AddNotificationType", m_ok, 1 }, { "RemoveNotificationType", m_ok, 1 }, N("GetParam", 6),
    { "SetParam", m_ok, 5 }, N("Clone", 3), N("SetStartPoint", 1), N("GetStartPoint", 1), N("SetLoopPoints", 2), N("GetLoopPoints", 2), { "SetPChannelsUsed", m_ok, 2 }, N("SetTrackConfig", 5), N("GetAudioPathConfig", 1), N("Compose", 4),
    { "Download", m_ok, 1 }, { "Unload", m_ok, 1 } };
static const Meth t_band[] = { UNK, { "CreateSegment", m_Ba_CreateSegment, 1 }, { "Download", m_ok, 1 }, { "Unload", m_ok, 1 } };
static const Meth t_perf[] = { UNK, { "Init", m_Pe_Init, 3 }, { "PlaySegment", m_Pe_PlaySegment, 5 }, { "Stop", m_Pe_Stop, 4 }, N("GetSegmentState", 2), { "SetPrepareTime", m_ok, 1 }, { "GetPrepareTime", m_Pe_PrepareTime, 1 }, { "SetBumperLength", m_ok, 1 },
    { "GetBumperLength", m_zero_out, 1 }, N("SendPMsg", 1), N("MusicToReferenceTime", 2), N("ReferenceToMusicTime", 3), { "IsPlaying", m_Pe_IsPlaying, 2 }, { "GetTime", m_Pe_GetTime, 2 }, { "AllocPMsg", m_Pe_AllocPMsg, 2 }, { "FreePMsg", m_Pe_FreePMsg, 1 },
    N("GetGraph", 1), N("SetGraph", 1), { "SetNotificationHandle", m_ok, 3 }, { "GetNotificationPMsg", m_Pe_GetNotificationPMsg, 1 }, { "AddNotificationType", m_ok, 1 }, { "RemoveNotificationType", m_ok, 1 }, { "AddPort", m_ok, 1 },
    { "RemovePort", m_ok, 1 }, { "AssignPChannelBlock", m_ok, 3 }, { "AssignPChannel", m_ok, 4 }, N("PChannelInfo", 4), N("DownloadInstrument", 8), { "Invalidate", m_ok, 2 }, N("GetParam", 6), { "SetParam", m_ok, 5 }, N("GetGlobalParam", 3),
    { "SetGlobalParam", m_Pe_SetGlobalParam, 3 }, N("GetLatencyTime", 1), N("GetQueueTime", 1), { "AdjustTime", m_ok, 2 }, { "CloseDown", m_Pe_CloseDown, 0 }, N("GetResolvedTime", 4), N("MIDIToMusic", 5), N("MusicToMIDI", 5), N("TimeToRhythm", 6),
    N("RhythmToTime", 6), N("InitAudio", 7), N("PlaySegmentEx", 9), N("StopEx", 4), N("ClonePMsg", 2), N("CreateAudioPath", 3), N("CreateStandardAudioPath", 4), N("SetDefaultAudioPath", 1), N("GetDefaultAudioPath", 1), N("GetParamEx", 7) };
static const Meth t_music[] = { UNK, N("EnumPort", 2), N("CreateMusicBuffer", 3), { "CreatePort", m_Mu_CreatePort, 4 }, N("EnumMasterClock", 2), N("GetMasterClock", 2), N("SetMasterClock", 1), { "Activate", m_ok, 1 }, N("GetDefaultPort", 1),
    { "SetDirectSound", m_ok, 2 }, N("SetExternalMasterClock", 1) };
static const Meth t_port[] = { UNK, N("PlayBuffer", 1), N("SetReadNotificationHandle", 1), N("Read", 1), N("DownloadInstrument", 4), N("UnloadInstrument", 1), N("GetLatencyClock", 1), N("GetRunningStats", 1), { "Compact", m_ok, 0 }, N("GetCaps", 1),
    N("DeviceIoControl", 7), { "SetNumChannelGroups", m_ok, 1 }, N("GetNumChannelGroups", 1), { "Activate", m_ok, 1 }, { "SetChannelPriority", m_ok, 3 }, N("GetChannelPriority", 3), { "SetDirectSound", m_ok, 2 }, N("GetFormat", 3) };
static const Meth t_state[] = { UNK, { "GetRepeats", m_zero_out, 1 }, { "GetSegment", m_Ss_GetSegment, 1 }, { "GetStartTime", m_Ss_GetStartTime, 1 }, { "GetSeek", m_zero_out, 1 }, { "GetStartPoint", m_zero_out, 1 }, N("SetTrackConfig", 5), N("GetObjectInPath", 7) };
static const Meth t_object[] = { UNK, { "GetDescriptor", m_GetDescriptor, 1 }, { "SetDescriptor", m_ok, 1 }, N("ParseDescriptor", 2) };
static const Meth t_persist[] = { UNK, { "GetClassID", m_GetClassID, 1 }, { "IsDirty", m_IsDirty, 0 }, { "Load", m_Load, 1 }, N("Save", 2), N("GetSizeMax", 1) };
static const Meth t_ks[] = { UNK, { "KsProperty", m_Ks_KsProperty, 5 }, N("KsMethod", 5), N("KsEvent", 5) };

uint32_t rt_CoCreateInstance(CPU* c)      /* ole32 CoCreateInstance(class, outer, context, iid, result) */
{
    uint32_t cls = IARG(c, 0), iid = IARG(c, 3), pp = IARG(c, 4); if (!pp) return E_POINTER;
    ST32(pp, 0); int k = guid_is(cls, &CL_Performance) ? K_PERF : class_kind(cls); const char* no = getenv("AVP2_NOMUSIC"); if (!k || (no && atoi(no))) return REGDB_E_CLASSNOTREG;
    if (!g_vt[K_PERF]) {
#define T(i, n, t) { i, n, t, sizeof t / sizeof t[0] }
        static const struct { int i; const char* n; const Meth* m; uint32_t cnt; } tabs[] = { T(K_DLS, "IDirectMusicCollection", t_dls), T(K_STYLE, "IDirectMusicStyle8", t_style), T(K_SEG, "IDirectMusicSegment8", t_seg), T(K_BAND, "IDirectMusicBand", t_band),
            T(K_PERF, "IDirectMusicPerformance8", t_perf), T(K_MUSIC, "IDirectMusic8", t_music), T(K_PORT, "IDirectMusicPort", t_port), T(K_STATE, "IDirectMusicSegmentState8", t_state), T(VT_OBJECT, "IDirectMusicObject", t_object),
            T(VT_PERSIST, "IPersistStream", t_persist), T(VT_KS, "IKsControl", t_ks) };
        for (uint32_t t = 0; t < sizeof tabs / sizeof tabs[0]; ++t) {
            uint32_t v = rt_malloc(4u * tabs[t].cnt);
            for (uint32_t i = 0; i < tabs[t].cnt; ++i) { char n[96]; snprintf(n, sizeof n, "%s::%s", tabs[t].n, tabs[t].m[i].name); uint32_t a = rt_register_hostfn(strdup(n), tabs[t].m[i].fn, 4u + 4u * (uint32_t)tabs[t].m[i].args); if (!a) return REGDB_E_CLASSNOTREG; ST32(v + 4u * i, a); }
            g_vt[tabs[t].i] = v;
        }
        const char* e = getenv("AVP2_MUSLOG"); g_mlog = e && atoi(e);
        if (getenv("AVP2_MUSTEST") && GA_CHANGE_INTENSITY && (g_tchange = rt_lifted_fn(GA_CHANGE_INTENSITY)) != NULL) rt_register_host(GA_CHANGE_INTENSITY, test_hook);
    }
    uint32_t o = new_obj(k, NULL), r = o;
    if (guid_is(iid, &I_Object)) r = o + 8; else if (guid_is(iid, &I_PersistStream)) r = o + 16;
    if (k == K_PERF) reverb();
    ST32(pp, r); return S_OK;
}
