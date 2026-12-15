// Fetching memory ahead of three game loops that walk long pointer chains. On hardware the game thread spent about 12% of its time
// waiting for memory in them (profile of 2026-12-12); the processor cannot guess the next address, but we can.
// The linker's --wrap sends the calls here (Makefile: only functions called from another lifted source file can be wrapped).
// Nothing here changes what the game computes: a prefetch has no effect on memory, whatever the address holds.
#include <stdio.h>
#include <stdlib.h>
#include "rt.h"
#include "rt_game.h"
void WRAP_LIGHT(__real_)(CPU*); void WRAP_OBJECTS(__real_)(CPU*);
static int on(void) { static int v = -1; if (v < 0) { const char* e = getenv("AVP2_AHEAD"); v = e && *e ? atoi(e) : 1; } return v; }   /* AVP2_AHEAD=0: off */
static int ok(uint32_t a) { return a >= 0x10000u && a < RT_GUEST_SIZE - 0x1000u; }

/* MainWorld::UpdateLightAnimPolies(LightAnim*): marks every polygon a changed light touches (this = r1, one stack argument) */
void WRAP_LIGHT(__wrap_)(CPU* c)
{
    if (!on()) { WRAP_LIGHT(__real_)(c); return; }
    uint32_t esp = c->r[4], anim = LD32(esp + 4), p = LD32(anim + 0x2C), n = LD16(anim + 0x30), wms = LD32(c->r[1] + 0x18C);
    uint32_t poly = anim, lastw = ~0u, polies = 0, plw = ~0u, plp = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (i + 32 < n) {                                       /* far ahead: the entry of the polygon table */
            uint32_t q = p + 4u * (i + 32), w = LD16(q);
            if (w != plw) { plw = w; plp = LD32(LD32(LD32(wms + 4u * w) + 4) + 0xA0); }
            __builtin_prefetch(g_mem + plp + 4u * LD16(q + 2), 0, 3);
        }
        uint32_t w = LD16(p + 4u * i);
        if (w != lastw) { lastw = w; polies = LD32(LD32(LD32(wms + 4u * w) + 4) + 0xA0); }
        if (i + 16 < n && LD16(p + 4u * (i + 16)) == w)         /* closer: the polygon */
            __builtin_prefetch(g_mem + LD32(polies + 4u * LD16(p + 4u * (i + 16) + 2)) + 0x15, 1, 3);
        poly = LD32(polies + 4u * LD16(p + 4u * i + 2));
        uint32_t f = LD8(poly + 0x15);
        if ((f & 0xC0u) != 0xC0u) ST8(poly + 0x15, f | 0xC0u);
    }
    if (on() == 2) {                                            /* AVP2_AHEAD=2: check against the original, which must find nothing left to do */
        static uint32_t calls, refs, bad; uint32_t miss = 0;
        for (uint32_t i = 0; i < n; ++i) { uint32_t q = p + 4u * i, o = LD32(LD32(LD32(LD32(wms + 4u * LD16(q)) + 4) + 0xA0) + 4u * LD16(q + 2)); if ((LD8(o + 0x15) & 0xC0u) != 0xC0u) ++miss; }
        WRAP_LIGHT(__real_)(c); refs += n;
        if (miss || c->r[0] != p + 4u * n || c->r[2] != poly || c->r[4] != esp + 8) ++bad;
        if (++calls % 50 == 1 || (bad && calls < 50)) fprintf(stderr, "[ahead]  light polygons: %u calls, %u polygons, %u calls differ\n", calls, refs, bad);
        return;
    }
    c->r[0] = p + 4u * n; c->r[2] = poly; c->r[4] = esp + 8;
}

/* A remembered list of the memory lines a loop reads, fetched in one go before the loop runs; walked again every 16th time. */
#define LINES 16384
typedef struct { uint32_t a[LINES], n, age; } Ahead;
static void add(Ahead* s, uint32_t a) { a &= ~63u; if (s->n < LINES && ok(a) && !(s->n && s->a[s->n - 1] == a)) s->a[s->n++] = a; }
static void fetch(const Ahead* s) { const uint8_t* m = g_mem; for (uint32_t i = 0; i < s->n; ++i) __builtin_prefetch(m + s->a[i], 0, 2); }

/* sm_UpdateClientInWorld(CServerMgr*, Client*): SendAllObjects looks at every object of the level */
static Ahead g_objs;
#ifdef WRAP_CLIENT                       /* not matched up for Primal Hunt yet */
void WRAP_CLIENT(__real_)(CPU*);
void WRAP_CLIENT(__wrap_)(CPU* c)
{
    uint32_t mgr = LD32(c->r[4] + 4);
    if (!on()) { WRAP_CLIENT(__real_)(c); return; }
    if (g_objs.age) fetch(&g_objs);
    WRAP_CLIENT(__real_)(c);
    if (g_objs.age++ % 16u) return;
    Ahead* s = &g_objs; s->n = 0;
    for (uint32_t k = 0; k < 11; ++k) {                         /* ObjectMgr::m_ObjectLists[NUM_OBJECTTYPES] */
        uint32_t head = mgr + 0x394u + 0x224u + 16u * k, l = LD32(head + 4);
        for (uint32_t m = 0; l != head && ok(l) && m < 20000; ++m, l = LD32(l + 4)) {
            uint32_t o = LD32(l + 8); if (!ok(o)) break;
            add(s, l + 4); add(s, o); add(s, o + 0x54); add(s, o + 0x88); add(s, o + 0xBC); add(s, o + 0x124);
            uint32_t t = LD8(o + 0xBC);
            if (t == 2) { uint32_t b = LD32(o + 0x1B0); add(s, o + 0x1B0); if (ok(b)) add(s, b); }   /* world model */
            else if (t == 1) add(s, o + 0x1F8);
        }
    }
}

#endif
/* CClientMgr's call right before UpdateSurfaceEffects (return address GA_AHEAD_SURF), which recalculates the texture coordinates of
   every polygon with a moving texture */
static Ahead g_surf;
void WRAP_OBJECTS(__wrap_)(CPU* c)
{
    uint32_t mgr = c->r[1], mine = LD32(c->r[4]) == GA_AHEAD_SURF;
    WRAP_OBJECTS(__real_)(c);
    if (!mine || !on()) return;
    Ahead* s = &g_surf;
    if (s->age++ % 16u) { fetch(s); return; }
    s->n = 0;
    uint32_t in = LD32(mgr + 0xF4);
    for (uint32_t m = 0; ok(in) && m < 4096 && s->n < LINES; ++m, in = LD32(in + 0x10)) {
        uint32_t bsp = LD32(in), sf = LD32(in + 4); if (!ok(bsp) || !ok(sf)) break;
        add(s, in); add(s, sf);
        uint32_t tab = LD32(bsp + 0xA0), i = LD16(sf + 0x38); if (!ok(tab)) break;
        for (uint32_t k = 0; i != 0xFFFFu && k < 65536 && s->n < LINES; ++k) {
            uint32_t pe = tab + 4u * i, p = LD32(pe); if (!ok(p)) break;
            uint32_t idx = LD32(p + 0x50), nv = LD16(p + 0x54); if (idx != p + 0x58) nv += LD16(p + 0x56);
            add(s, pe); add(s, p + 0x44);
            for (uint32_t v = 0; v < nv && v < 256; ++v) { add(s, p + 0x58 + 24u * v); add(s, LD32(p + 0x58 + 24u * v)); }
            i = LD16(p + 0x44);
        }
    }
}
void rt_ahead_log(void) { fprintf(stderr, "[ahead]  %u lines for the objects, %u for the moving textures\n", g_objs.n, g_surf.n); }
