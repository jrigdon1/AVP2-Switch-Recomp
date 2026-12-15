// Music: plays DirectMusic segments (.sgt), styles (.sty) and DLS level 1 instrument banks (.dls), as AVP2 uses them.
// A segment holds tempo, time signatures, bands, mutes and one or more pairs of command + style tracks: each command names
// a groove level, the style pattern with that level is repeated until the next command, and for every part of the pattern
// one of its variations is picked at random. Notes and controller curves drive a 64-voice DLS synth with a reverb.
// The game's thread loads objects and queues segments; the sequencer and the synth run on the audio thread (mus_mix, called
// by rt_audio_mix). One lock covers everything that both sides touch. The DirectMusic interfaces are in rt_dmusic.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rt_music.h"
#include "rt_host.h"
#include <time.h>
static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u; }
static uint64_t g_us, g_frames;        /* time spent in mus_mix, frames made, since the last mus_log */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static SRWLOCK g_lk = SRWLOCK_INIT;
static void lk(void) { AcquireSRWLockExclusive(&g_lk); }
static void ulk(void) { ReleaseSRWLockExclusive(&g_lk); }
#else
#include <pthread.h>
static pthread_mutex_t g_lk = PTHREAD_MUTEX_INITIALIZER;
static void lk(void) { pthread_mutex_lock(&g_lk); }
static void ulk(void) { pthread_mutex_unlock(&g_lk); }
#endif
#define RATE RT_AUDIO_RATE
#define QN 768.0                        /* music time per quarter note */
#define NPC 256                         /* performance channels */
#define MAXV 64
#define PI_F 3.14159265358979f
static uint32_t u16(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static int s16(const uint8_t* p) { return (int16_t)u16(p); }
static uint32_t u32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static int32_t s32(const uint8_t* p) { return (int32_t)u32(p); }
#define PUSH(a, n, ...) do { if (!((n) & ((n) - 1))) (a) = realloc((a), ((n) ? 2u * (size_t)(n) : 1u) * sizeof *(a)); (a)[(n)++] = __VA_ARGS__; } while (0)   /* capacity = power of two */

/* ---- objects ---- */
typedef struct {
    float lfo_hz, lfo_delay, lfo_pitch, lfo_db, mod_pitch, mod_db;                     /* seconds, cents, dB */
    float a1, d1, s1, r1, a1_vel, d1_key, a2, d2, s2, r2, eg2_pitch, pan;
} Art;
typedef struct { int16_t* pcm; uint32_t n; int rate; int unity, fine; float gain_db; int loop; uint32_t ls, ll; } Wave;
typedef struct { uint8_t klo, khi, vlo, vhi; int self_ok, group, has_art, has_smp, wave, unity, fine, loop; uint32_t ls, ll; float gain_db; Art art; } Region;
typedef struct { uint32_t patch; Region* r; int nr; } Instr;
typedef struct { MObj o; Wave* w; int nw; Instr* in; int nin; } Dls;
typedef struct { uint32_t patch, ch, flags; int pan, vol, transpose, prio; Dls* dls; Instr* in; } BandIn;
typedef struct { MObj o; BandIn* in; int n; } Band;
typedef struct { int beats, unit, grids; } Sig;
typedef struct { uint32_t grid, var, dur; int ofs, value, vel, mode; } SNote;
typedef struct { uint32_t grid, var, dur, reset; int ofs, a, b, r, type, shape, cc, flags; } SCurve;
typedef struct { uint8_t guid[16]; Sig sig; uint32_t choice[32]; int measures, mode; SNote* n; int nn; SCurve* c; int nc; } Part;
typedef struct { int part; uint32_t ch; int lock, sub, rnd, last; } PRef;
typedef struct { uint16_t name[64]; Sig sig; int lo, hi, emb, measures; PRef* p; int np; uint32_t mrep, mstart, mls, mle, mres; } Pat;
typedef struct { MObj o; Sig sig; double tempo; Band** b; int nb; Part* part; int npart; Pat* pat; int npat; } Style;
typedef struct { double t, bpm; } Tempo;
typedef struct { uint32_t t; Sig s; } SigAt;
typedef struct { uint32_t t; Band* b; } BandAt;
typedef struct { uint32_t t, ch, map; } Mute;
typedef struct { uint32_t t; int groove; } Cmd;
typedef struct { uint32_t t; Style* s; } StyleAt;
typedef struct { uint32_t group; Cmd* c; int nc; } CmdTrack;
typedef struct { uint32_t group; StyleAt* s; int ns; } StyTrack;
typedef struct { double t; int kind, ch; float dur, reset; int16_t a, b, r; uint8_t type, shape, cc, flags; } Ev;   /* kind 0 note (a key, b velocity), 1 curve */
typedef struct {
    MObj o; uint32_t repeats, length, start, ls, le, res;
    Tempo* tp; int ntp; SigAt* sg; int nsg; BandAt* b; int nb; Mute* m; int nm; CmdTrack* ct; int nct; StyTrack* st; int nst; Ev* ev; int nev;
    Style* mstyle; int mpat;                                                            /* a motif: one pattern of a style */
    int unknown;                                                                          /* tracks and events this code does not play */
} Seg;

static void obj_free(MObj* o);
static void unref(MObj* o) { if (o && --o->refs <= 0) obj_free(o); }                      /* locked */
void mus_ref(MObj* o) { if (o) { lk(); o->refs++; ulk(); } }
void mus_unref(MObj* o) { if (o) { lk(); unref(o); ulk(); } }
static void obj_free(MObj* o)
{
    if (o->kind == MK_DLS) {
        Dls* d = (Dls*)o; for (int i = 0; i < d->nw; ++i) free(d->w[i].pcm);
        for (int i = 0; i < d->nin; ++i) free(d->in[i].r);
        free(d->w); free(d->in);
    } else if (o->kind == MK_BAND) {
        Band* b = (Band*)o; for (int i = 0; i < b->n; ++i) if (b->in[i].dls) unref(&b->in[i].dls->o);
        free(b->in);
    } else if (o->kind == MK_STYLE) {
        Style* s = (Style*)o; for (int i = 0; i < s->nb; ++i) unref(&s->b[i]->o);
        for (int i = 0; i < s->npart; ++i) { free(s->part[i].n); free(s->part[i].c); }
        for (int i = 0; i < s->npat; ++i) free(s->pat[i].p);
        free(s->b); free(s->part); free(s->pat);
    } else if (o->kind == MK_SEG) {
        Seg* s = (Seg*)o; for (int i = 0; i < s->nb; ++i) unref(&s->b[i].b->o);
        for (int i = 0; i < s->nct; ++i) free(s->ct[i].c);
        for (int i = 0; i < s->nst; ++i) { for (int k = 0; k < s->st[i].ns; ++k) unref(&s->st[i].s[k].s->o); free(s->st[i].s); }
        if (s->mstyle) unref(&s->mstyle->o);
        free(s->tp); free(s->sg); free(s->b); free(s->m); free(s->ct); free(s->st); free(s->ev);
    }
    free(o);
}
static void* obj_new(int kind, size_t n) { MObj* o = calloc(1, n); o->kind = kind; o->refs = 1; return o; }

/* ---- RIFF ---- */
typedef struct { const uint8_t *p, *e, *d; uint32_t n; char id[5], type[5]; } Rd;       /* after rd_next: id, payload d/n; LIST/RIFF: type, d/n = the contents */
static Rd rd_of(const uint8_t* d, uint32_t n) { Rd r; memset(&r, 0, sizeof r); r.p = d; r.e = d + n; return r; }
static Rd rd_in(const Rd* r) { return rd_of(r->d, r->n); }
static int rd_next(Rd* r)
{
    if (r->e - r->p < 8) return 0;
    memcpy(r->id, r->p, 4); uint32_t s = u32(r->p + 4), left = (uint32_t)(r->e - r->p) - 8u; if (s > left) s = left;
    r->d = r->p + 8; r->n = s; r->type[0] = 0; r->p += 8 + s; if ((s & 1) && r->p < r->e) r->p++;
    if ((!memcmp(r->id, "LIST", 4) || !memcmp(r->id, "RIFF", 4)) && s >= 4) { memcpy(r->type, r->d, 4); r->d += 4; r->n -= 4; }
    return 1;
}
#define IS(r, s) (!memcmp((r).type[0] ? (r).type : (r).id, s, 4))
static void wcopy(uint16_t* dst, int cap, const uint8_t* p, uint32_t n)
{
    int k = 0; for (; k + 1 < cap && 2u * (uint32_t)k + 1u < n; ++k) { dst[k] = (uint16_t)u16(p + 2 * k); if (!dst[k]) break; }
    dst[k] = 0;
}
static void get_unfo(uint16_t* name, Rd r) { Rd i = rd_in(&r); while (rd_next(&i)) if (IS(i, "UNAM")) wcopy(name, 64, i.d, i.n); }
static int weq(const uint16_t* a, const uint16_t* b)
{
    for (;; ++a, ++b) { int x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return 0; if (!x) return 1; }
}
const char* mus_name(MObj* o) { static char b[65]; int i = 0; if (o) for (; i < 64 && o->name[i]; ++i) b[i] = o->name[i] < 128 ? (char)o->name[i] : '?'; b[i] = 0; return b; }
static Sig sig_at(const uint8_t* p) { Sig s = { p[0] ? p[0] : 4, p[1] ? p[1] : 256, u16(p + 2) ? (int)u16(p + 2) : 4 }; return s; }
static double beat_len(Sig s) { return 4.0 * QN / s.unit; }
static double meas_len(Sig s) { return beat_len(s) * s.beats; }
static MObj* get_dmrf(Rd r, MResolve res, void* ctx, int kind)
{
    MRef m; memset(&m, 0, sizeof m); Rd i = rd_in(&r);
    while (rd_next(&i)) {
        if (IS(i, "refh") && i.n >= 20) { memcpy(m.cls, i.d, 16); m.valid = u32(i.d + 16); }
        else if (IS(i, "guid") && i.n >= 16) memcpy(m.guid, i.d, 16);
        else if (IS(i, "name")) wcopy(m.name, 64, i.d, i.n);
        else if (IS(i, "file")) wcopy(m.file, 260, i.d, i.n);
    }
    MObj* o = res ? res(ctx, &m, kind) : NULL;
    if (o && o->kind != kind) { mus_unref(o); o = NULL; }
    return o;
}

/* ---- DLS ---- */
static float tc_sec(double tc) { return tc <= -32000.0 ? 0.0f : (float)pow(2.0, tc / 1200.0); }
static void art_con(Art* a, const uint8_t* p)
{
    uint32_t src = u16(p), ctl = u16(p + 2), dst = u16(p + 4); double v = s32(p + 8) / 65536.0;
    if (src == 0 && ctl == 0) switch (dst) {
        case 0x104: a->lfo_hz = (float)(440.0 * pow(2.0, (v - 6900.0) / 1200.0)); break;
        case 0x105: a->lfo_delay = tc_sec(v); break;
        case 0x206: a->a1 = tc_sec(v); break;  case 0x207: a->d1 = tc_sec(v); break;  case 0x209: a->r1 = tc_sec(v); break;  case 0x20a: a->s1 = (float)(v / 1000.0); break;
        case 0x30a: a->a2 = tc_sec(v); break;  case 0x30b: a->d2 = tc_sec(v); break;  case 0x30d: a->r2 = tc_sec(v); break;  case 0x30e: a->s2 = (float)(v / 1000.0); break;
        case 4: a->pan = (float)(v / 1000.0); break;                                     /* -0.5 .. 0.5 */
    }
    else if (src == 1 && dst == 3) *(ctl == 0x81 ? &a->mod_pitch : &a->lfo_pitch) = (float)v;
    else if (src == 1 && dst == 1) *(ctl == 0x81 ? &a->mod_db : &a->lfo_db) = (float)(v / 10.0);
    else if (src == 5 && dst == 3) a->eg2_pitch = (float)v;
    else if (src == 2 && dst == 0x206) a->a1_vel = (float)v;
    else if (src == 3 && dst == 0x207) a->d1_key = (float)v;
}
static int get_art(Art* a, Rd r)
{
    int any = 0; Rd i = rd_in(&r);
    while (rd_next(&i)) if (IS(i, "art1") && i.n >= 8) {
        uint32_t h = u32(i.d), n = u32(i.d + 4);
        for (uint32_t k = 0; k < n && h + 12u * (k + 1) <= i.n; ++k) art_con(a, i.d + h + 12u * k);
        any = 1;
    }
    return any;
}
static void get_wsmp(const Rd* i, int* unity, int* fine, float* db, int* loop, uint32_t* ls, uint32_t* ll)
{
    if (i->n < 20) return;
    uint32_t h = u32(i->d); *unity = (int)u16(i->d + 4); *fine = s16(i->d + 6); *db = (float)(s32(i->d + 8) / 655360.0); *loop = 0;
    if (u32(i->d + 16) && h + 16u <= i->n) { *loop = 1; *ls = u32(i->d + h + 8); *ll = u32(i->d + h + 12); }
}
static void parse_wave(Wave* w, Rd r)
{
    Rd i = rd_in(&r); int ch = 1, bits = 16, tag = 1; memset(w, 0, sizeof *w); w->rate = 22050; w->unity = 60;
    while (rd_next(&i)) {
        if (IS(i, "fmt ") && i.n >= 16) { tag = (int)u16(i.d); ch = (int)u16(i.d + 2); w->rate = (int)u32(i.d + 4); bits = (int)u16(i.d + 14); }
        else if (IS(i, "wsmp")) get_wsmp(&i, &w->unity, &w->fine, &w->gain_db, &w->loop, &w->ls, &w->ll);
        else if (IS(i, "data") && !w->pcm && tag == 1 && (bits == 8 || bits == 16) && ch >= 1) {
            uint32_t b = (uint32_t)(bits / 8 * ch); w->n = i.n / b; w->pcm = malloc(2u * ((size_t)w->n + 2u));
            for (uint32_t k = 0; k < w->n; ++k) w->pcm[k] = (int16_t)(bits == 16 ? s16(i.d + k * b) : (i.d[k * b] - 128) * 256);
            w->pcm[w->n] = w->pcm[w->n + 1] = 0;
        }
    }
}
static Art art_default(void) { Art a; memset(&a, 0, sizeof a); a.lfo_hz = 5.0f; a.lfo_delay = 0.01f; a.s1 = 1.0f; return a; }
static Region parse_rgn(Rd r)
{
    Region g; memset(&g, 0, sizeof g); g.khi = g.vhi = 127; g.unity = 60; g.wave = -1; g.art = art_default(); Rd q = rd_in(&r);
    while (rd_next(&q)) {
        if (IS(q, "rgnh") && q.n >= 12) {
            g.klo = (uint8_t)u16(q.d); g.khi = (uint8_t)u16(q.d + 2); g.vlo = (uint8_t)u16(q.d + 4); g.vhi = (uint8_t)u16(q.d + 6);
            if (!g.vhi) g.vhi = 127;                                                   /* DLS 1 banks often leave the velocity range 0-0: any */
            g.self_ok = (int)(u16(q.d + 8) & 1); g.group = (int)u16(q.d + 10);
        }
        else if (IS(q, "wsmp")) { g.has_smp = 1; get_wsmp(&q, &g.unity, &g.fine, &g.gain_db, &g.loop, &g.ls, &g.ll); }
        else if (IS(q, "wlnk") && q.n >= 12) g.wave = (int)u32(q.d + 8);
        else if (IS(q, "lart")) g.has_art = get_art(&g.art, q);
    }
    return g;
}
static Instr parse_ins(Rd r)
{
    Instr in; memset(&in, 0, sizeof in); Art ia = art_default(); Rd i = rd_in(&r);
    while (rd_next(&i)) {
        if (IS(i, "insh") && i.n >= 12) { uint32_t bank = u32(i.d + 4); in.patch = (bank & 0x80000000u) | (bank >> 8 & 0x7f) << 16 | (bank & 0x7f) << 8 | (u32(i.d + 8) & 0x7f); }
        else if (IS(i, "lart")) get_art(&ia, i);
        else if (IS(i, "lrgn")) { Rd lr = rd_in(&i); while (rd_next(&lr)) if (IS(lr, "rgn ")) PUSH(in.r, in.nr, parse_rgn(lr)); }
    }
    for (int k = 0; k < in.nr; ++k) if (!in.r[k].has_art) in.r[k].art = ia;
    return in;
}
static Dls* parse_dls(const uint8_t* d, uint32_t n)
{
    Rd r = rd_of(d, n); if (!rd_next(&r) || !IS(r, "DLS ")) return NULL;
    Dls* b = obj_new(MK_DLS, sizeof *b); Rd c = rd_in(&r); const uint8_t* tbl = NULL; uint32_t ntbl = 0; uint32_t* wofs = NULL; int nofs = 0;
    while (rd_next(&c)) {
        if (IS(c, "dlid") && c.n >= 16) { memcpy(b->o.guid, c.d, 16); b->o.has_guid = 1; }
        else if (IS(c, "ptbl") && c.n >= 8) { uint32_t h = u32(c.d); ntbl = u32(c.d + 4); if (h > c.n) h = c.n; if (ntbl > (c.n - h) / 4u) ntbl = (c.n - h) / 4u; tbl = c.d + h; }
        else if (IS(c, "wvpl")) {
            Rd pool = rd_in(&c);
            while (rd_next(&pool)) if (IS(pool, "wave")) { Wave w; parse_wave(&w, pool); PUSH(wofs, nofs, (uint32_t)(pool.d - 12 - c.d)); PUSH(b->w, b->nw, w); }
        }
        else if (IS(c, "INFO")) {
            Rd i = rd_in(&c); while (rd_next(&i)) if (IS(i, "INAM")) { uint32_t k = 0; for (; k < 63 && k < i.n && i.d[k]; ++k) b->o.name[k] = i.d[k]; b->o.name[k] = 0; }
        }
        else if (IS(c, "lins")) { Rd li = rd_in(&c); while (rd_next(&li)) if (IS(li, "ins ")) PUSH(b->in, b->nin, parse_ins(li)); }
    }
    /* wave links: cue index -> offset in the pool -> wave; then everything a region leaves out comes from its wave */
    for (int i = 0; i < b->nin; ++i) for (int k = 0; k < b->in[i].nr; ++k) {
        Region* g = &b->in[i].r[k]; int w = -1;
        if (g->wave >= 0 && (uint32_t)g->wave < ntbl) { uint32_t o = u32(tbl + 4 * g->wave); for (int q = 0; q < nofs; ++q) if (wofs[q] == o) w = q; }
        g->wave = w >= 0 && b->w[w].pcm ? w : -1; if (g->wave < 0) continue;
        Wave* v = &b->w[w]; if (!g->has_smp) { g->unity = v->unity; g->fine = v->fine; g->gain_db = v->gain_db; g->loop = v->loop; g->ls = v->ls; g->ll = v->ll; }
        if (g->loop && (g->ll < 2 || g->ls >= v->n)) g->loop = 0;
        if (g->loop && g->ls + g->ll > v->n) g->ll = v->n - g->ls;
        if (g->loop && g->ll < 2) g->loop = 0;
    }
    free(wofs); return b;
}

/* ---- bands, styles ---- */
static Band* parse_band(Rd r, MResolve res, void* ctx)
{
    Band* b = obj_new(MK_BAND, sizeof *b); Rd i = rd_in(&r);
    while (rd_next(&i)) {
        if (IS(i, "guid") && i.n >= 16) { memcpy(b->o.guid, i.d, 16); b->o.has_guid = 1; }
        else if (IS(i, "UNFO")) get_unfo(b->o.name, i);
        else if (IS(i, "lbil")) {
            Rd l = rd_in(&i);
            while (rd_next(&l)) if (IS(l, "lbin")) {
                BandIn x; memset(&x, 0, sizeof x); int ok = 0; Rd q = rd_in(&l);
                while (rd_next(&q)) {
                    if (IS(q, "bins") && q.n >= 36) {
                        x.patch = u32(q.d); x.ch = u32(q.d + 24); x.flags = u32(q.d + 28); x.pan = q.d[32]; x.vol = q.d[33]; x.transpose = s16(q.d + 34); ok = 1;
                    }
                    else if (IS(q, "DMRF") && !x.dls) x.dls = (Dls*)get_dmrf(q, res, ctx, MK_DLS);
                }
                if (x.dls) for (int k = 0; k < x.dls->nin; ++k) if (x.dls->in[k].patch == x.patch) { x.in = &x.dls->in[k]; break; }
                if (ok && x.ch < NPC) PUSH(b->in, b->n, x); else if (x.dls) mus_unref(&x.dls->o);
            }
        }
    }
    return b;
}
static void parse_part(Part* p, Rd r)
{
    memset(p, 0, sizeof *p); p->sig = (Sig){ 4, 4, 4 }; p->measures = 1; Rd i = rd_in(&r);
    while (rd_next(&i)) {
        uint32_t z = i.n >= 4 ? u32(i.d) : 0;
        if (IS(i, "prth") && i.n >= 151) {
            p->sig = sig_at(i.d); for (int k = 0; k < 32; ++k) p->choice[k] = u32(i.d + 4 + 4 * k);
            memcpy(p->guid, i.d + 132, 16); p->measures = (int)u16(i.d + 148); p->mode = i.d[150]; if (p->measures < 1) p->measures = 1;
        }
        else if (IS(i, "note") && z >= 20 && z < 4096) for (uint32_t o = 4; o + z <= i.n; o += z) {
            const uint8_t* d = i.d + o; SNote x = { u32(d), u32(d + 4), u32(d + 8), s16(d + 12), (int)u16(d + 14), d[16], z > 21 ? d[21] : 16 }; PUSH(p->n, p->nn, x);
        }
        else if (IS(i, "crve") && z >= 28 && z < 4096) for (uint32_t o = 4; o + z <= i.n; o += z) {
            const uint8_t* d = i.d + o;
            SCurve x = { u32(d), u32(d + 4), u32(d + 8), u32(d + 12), s16(d + 16), s16(d + 18), s16(d + 20), s16(d + 22), d[24], d[25], d[26], d[27] }; PUSH(p->c, p->nc, x);
        }
    }
}
static Style* parse_style(const uint8_t* d, uint32_t n, MResolve res, void* ctx)
{
    Rd r = rd_of(d, n); if (!rd_next(&r) || !IS(r, "DMST")) return NULL;
    Style* s = obj_new(MK_STYLE, sizeof *s); s->sig = (Sig){ 4, 4, 4 }; s->tempo = 120; Rd c = rd_in(&r);
    while (rd_next(&c)) {
        if (IS(c, "styh") && c.n >= 12) { s->sig = sig_at(c.d); memcpy(&s->tempo, c.d + 4, 8); if (!(s->tempo >= 1 && s->tempo <= 1000)) s->tempo = 120; }
        else if (IS(c, "guid") && c.n >= 16) { memcpy(s->o.guid, c.d, 16); s->o.has_guid = 1; }
        else if (IS(c, "UNFO")) get_unfo(s->o.name, c);
        else if (IS(c, "DMBD")) PUSH(s->b, s->nb, parse_band(c, res, ctx));
        else if (IS(c, "part")) { Part p; parse_part(&p, c); PUSH(s->part, s->npart, p); }
        else if (IS(c, "pttn")) {
            Pat p; memset(&p, 0, sizeof p); p.sig = s->sig; p.measures = 1; Rd i = rd_in(&c);
            while (rd_next(&i)) {
                if (IS(i, "ptnh") && i.n >= 10) { p.sig = sig_at(i.d); p.lo = i.d[4]; p.hi = i.d[5]; p.emb = (int)u16(i.d + 6); p.measures = (int)u16(i.d + 8); if (p.measures < 1) p.measures = 1; }
                else if (IS(i, "UNFO")) get_unfo(p.name, i);
                else if (IS(i, "mtfs") && i.n >= 20) { p.mrep = u32(i.d); p.mstart = u32(i.d + 4); p.mls = u32(i.d + 8); p.mle = u32(i.d + 12); p.mres = u32(i.d + 16); }
                else if (IS(i, "pref")) {
                    Rd q = rd_in(&i);
                    while (rd_next(&q)) if (IS(q, "prfc") && q.n >= 20) {
                        PRef x; memset(&x, 0, sizeof x); x.part = x.last = -1; x.ch = u16(q.d + 16); x.lock = q.d[18]; x.sub = q.d[19]; x.rnd = q.n > 21 ? q.d[21] : 1;
                        for (int k = 0; k < s->npart; ++k) if (!memcmp(s->part[k].guid, q.d, 16)) x.part = k;
                        if (x.part >= 0 && x.ch < NPC) PUSH(p.p, p.np, x);
                    }
                }
            }
            PUSH(s->pat, s->npat, p);
        }
    }
    return s;
}

/* ---- segments ---- */
static int ev_cmp(const void* a, const void* b) { double x = ((const Ev*)a)->t, y = ((const Ev*)b)->t; return x < y ? -1 : x > y; }
static void parse_seq(Seg* s, Rd r)
{
    Rd q = rd_in(&r);
    while (rd_next(&q)) {
        uint32_t z = q.n >= 4 ? u32(q.d) : 0; if (z > 4096) z = 0;
        if (IS(q, "evtl") && z >= 17) for (uint32_t o = 4; o + z <= q.n; o += z) {
            const uint8_t* e = q.d + o; uint32_t ch = u32(e + 8); if (ch >= NPC) continue;
            int st = e[14] & 0xf0; Ev x; memset(&x, 0, sizeof x); x.t = s32(e) + s16(e + 12); x.ch = (int)ch; x.dur = (float)u32(e + 4);
            if (st == 0x90) { x.a = e[15]; x.b = e[16]; PUSH(s->ev, s->nev, x); }
            else if (st == 0xb0) { x.kind = 1; x.type = 4; x.shape = 1; x.cc = e[15]; x.a = x.b = e[16]; x.dur = 0; PUSH(s->ev, s->nev, x); }
            else s->unknown++;
        }
        else if (IS(q, "curl") && z >= 28) for (uint32_t o = 4; o + z <= q.n; o += z) {
            const uint8_t* e = q.d + o; uint32_t ch = u32(e + 12); if (ch >= NPC) continue;
            Ev x; memset(&x, 0, sizeof x); x.kind = 1; x.t = s32(e) + s16(e + 16); x.ch = (int)ch; x.dur = (float)u32(e + 4); x.reset = (float)u32(e + 8);
            x.a = (int16_t)s16(e + 18); x.b = (int16_t)s16(e + 20); x.r = (int16_t)s16(e + 22); x.type = e[24]; x.shape = e[25]; x.cc = e[26]; x.flags = e[27]; PUSH(s->ev, s->nev, x);
        }
    }
}
static void parse_track(Seg* s, Rd t, MResolve res, void* ctx)
{
    Rd i = rd_in(&t); uint32_t group = 1;
    while (rd_next(&i)) {
        uint32_t z = i.n >= 4 && !i.type[0] ? u32(i.d) : 0; if (z > 4096) z = 0;
        if (IS(i, "trkh") && i.n >= 24) group = u32(i.d + 20);
        else if (IS(i, "tetr")) { if (z >= 16) for (uint32_t o = 4; o + z <= i.n; o += z) { Tempo x; x.t = s32(i.d + o); memcpy(&x.bpm, i.d + o + 8, 8); if (x.bpm >= 1 && x.bpm <= 1000) PUSH(s->tp, s->ntp, x); } }
        else if (IS(i, "tims")) { if (z >= 8) for (uint32_t o = 4; o + z <= i.n; o += z) { SigAt x = { u32(i.d + o), sig_at(i.d + o + 4) }; PUSH(s->sg, s->nsg, x); } }
        else if (IS(i, "mute")) { if (z >= 12) for (uint32_t o = 4; o + z <= i.n; o += z) { Mute x = { u32(i.d + o), u32(i.d + o + 4), u32(i.d + o + 8) }; if (x.ch < NPC) PUSH(s->m, s->nm, x); } }
        else if (IS(i, "cmnd")) {
            CmdTrack k = { group, NULL, 0 }; if (z >= 9) for (uint32_t o = 4; o + z <= i.n; o += z) { Cmd x = { u32(i.d + o), i.d[o + 8] }; PUSH(k.c, k.nc, x); }
            PUSH(s->ct, s->nct, k);
        }
        else if (IS(i, "sttr")) {
            StyTrack k = { group, NULL, 0 }; Rd q = rd_in(&i);
            while (rd_next(&q)) if (IS(q, "strf")) {
                uint32_t at = 0; Style* y = NULL; Rd v = rd_in(&q);
                while (rd_next(&v)) { if (IS(v, "stmp") && v.n >= 4) at = u32(v.d); else if (IS(v, "DMRF") && !y) y = (Style*)get_dmrf(v, res, ctx, MK_STYLE); }
                if (y) { StyleAt x = { at, y }; PUSH(k.s, k.ns, x); }
            }
            PUSH(s->st, s->nst, k);
        }
        else if (IS(i, "DMBT")) {
            Rd q = rd_in(&i);
            while (rd_next(&q)) if (IS(q, "lbdl")) {
                Rd v = rd_in(&q);
                while (rd_next(&v)) if (IS(v, "lbnd")) {
                    uint32_t at = 0; Band* y = NULL; Rd w = rd_in(&v);
                    while (rd_next(&w)) { if (IS(w, "bdih") && w.n >= 4) at = s32(w.d) < 0 ? 0 : u32(w.d); else if (IS(w, "DMBD") && !y) y = parse_band(w, res, ctx); }
                    if (y) { BandAt x = { at, y }; PUSH(s->b, s->nb, x); }
                }
            }
        }
        else if (IS(i, "seqt")) parse_seq(s, i);
        else if (!IS(i, "trkx") && !IS(i, "guid") && !IS(i, "UNFO")) s->unknown++;
    }
}
static Seg* parse_seg(const uint8_t* d, uint32_t n, MResolve res, void* ctx)
{
    Rd r = rd_of(d, n); if (!rd_next(&r) || !IS(r, "DMSG")) return NULL;
    Seg* s = obj_new(MK_SEG, sizeof *s); s->mpat = -1; Rd c = rd_in(&r);
    while (rd_next(&c)) {
        if (IS(c, "segh") && c.n >= 24) { s->repeats = u32(c.d); s->length = u32(c.d + 4); s->start = u32(c.d + 8); s->ls = u32(c.d + 12); s->le = u32(c.d + 16); s->res = u32(c.d + 20); }
        else if (IS(c, "guid") && c.n >= 16) { memcpy(s->o.guid, c.d, 16); s->o.has_guid = 1; }
        else if (IS(c, "UNFO")) get_unfo(s->o.name, c);
        else if (IS(c, "trkl")) { Rd t = rd_in(&c); while (rd_next(&t)) if (IS(t, "DMTK")) parse_track(s, t, res, ctx); }
    }
    if (!s->length) s->length = 1;
    if (s->start >= s->length) s->start = 0;
    if (s->le > s->length) s->le = s->length;
    if (s->ls >= (s->le ? s->le : s->length)) s->ls = 0;
    if (s->nev) qsort(s->ev, (size_t)s->nev, sizeof(Ev), ev_cmp);
    return s;
}
MObj* mus_parse(int kind, const uint8_t* d, uint32_t n, MResolve res, void* ctx)
{
    if (kind == MK_DLS) return (MObj*)parse_dls(d, n);
    if (kind == MK_STYLE) return (MObj*)parse_style(d, n, res, ctx);
    if (kind == MK_SEG) return (MObj*)parse_seg(d, n, res, ctx);
    if (kind == MK_BAND) { Rd r = rd_of(d, n); return rd_next(&r) && IS(r, "DMBD") ? (MObj*)parse_band(r, res, ctx) : NULL; }
    return NULL;
}
MObj* mus_style_band(MObj* o, const uint16_t* name)
{
    Style* s = (Style*)o; if (!o || o->kind != MK_STYLE) return NULL;
    for (int i = 0; i < s->nb; ++i) if (!name || weq(s->b[i]->o.name, name)) { mus_ref(&s->b[i]->o); return &s->b[i]->o; }
    return NULL;
}
MObj* mus_style_motif(MObj* o, const uint16_t* name)
{
    Style* s = (Style*)o; if (!o || o->kind != MK_STYLE) return NULL;
    for (int i = 0; i < s->npat; ++i) if (s->pat[i].emb && weq(s->pat[i].name, name)) {
        Seg* g = obj_new(MK_SEG, sizeof *g); Pat* p = &s->pat[i]; memcpy(g->o.name, p->name, sizeof p->name);
        g->mstyle = s; g->mpat = i; mus_ref(o); g->length = (uint32_t)(meas_len(p->sig) * p->measures); g->repeats = p->mrep; g->res = p->mres;
        g->start = p->mstart < g->length ? p->mstart : 0; g->le = p->mle <= g->length ? p->mle : 0; g->ls = p->mls < (g->le ? g->le : g->length) ? p->mls : 0; return &g->o;
    }
    return NULL;
}
MObj* mus_band_segment(MObj* o)
{
    if (!o || o->kind != MK_BAND) return NULL;
    Seg* g = obj_new(MK_SEG, sizeof *g); g->mpat = -1; g->length = 1; memcpy(g->o.name, o->name, sizeof o->name);
    BandAt x = { 0, (Band*)o }; mus_ref(o); PUSH(g->b, g->nb, x); return &g->o;
}
uint32_t mus_seg_length(MObj* s) { return ((Seg*)s)->length; }
uint32_t mus_seg_repeats(MObj* s) { return ((Seg*)s)->repeats; }
void mus_seg_set_repeats(MObj* s, uint32_t n) { lk(); ((Seg*)s)->repeats = n; ulk(); }

/* ---- the synth ---- */
typedef struct { Instr* in; Dls* dls; float vol, expr, pan, bend, mod; int transpose; } Chan;
typedef struct {
    int on, ch, key, rel, fast, fresh, st1, st2; uint32_t owner, age, n; Dls* d; Region* g; int16_t* pcm;
    double pos, step0, end;                                                             /* end: music time of the note's end */
    float amp, e1, e2, t, phase, ka, kd, gl, gr;                                        /* amp: velocity and sample gain; e1: level in the attack, afterwards dB below full */
} Vox;
static Chan g_ch[NPC]; static Vox g_vx[MAXV]; static int g_nv = MAXV; static uint32_t g_age;
static double g_now, g_bpm = 120;       /* the music clock */
static float g_vol = 1, g_volc = 1; static uint32_t g_rnd = 1;
static uint32_t st_notes, st_noinst, st_nokey, st_stolen, st_peakv, st_played, st_nopat; static float st_peak;
static int rnd(int n) { g_rnd = g_rnd * 1103515245u + 12345u; return (int)((g_rnd >> 16) % (uint32_t)n); }
static float db_amp(float db) { return powf(10.0f, db / 20.0f); }
static void vox_free(Vox* v) { if (v->on) { v->on = 0; unref(&v->d->o); } }
static void vox_release(Vox* v)
{
    if (v->rel) return;
    if (v->st1 == 0) v->e1 = v->e1 > 1e-5f ? -20.0f * log10f(v->e1) : 96.0f;
    v->rel = 1; v->st1 = 3; v->st2 = 3;
}
static void note_on(int ch, int key, int vel, double end, uint32_t owner)
{
    Chan* c = &g_ch[ch]; st_notes++; if (!c->in) { st_noinst++; return; }
    key += c->transpose; if (key < 0 || key > 127 || vel <= 0) { st_nokey++; return; }
    Region* g = NULL; for (int i = 0; i < c->in->nr && !g; ++i) { Region* r = &c->in->r[i]; if (key >= r->klo && key <= r->khi && vel >= r->vlo && vel <= r->vhi && r->wave >= 0) g = r; }
    if (!g) { st_nokey++; return; }
    for (int i = 0; i < MAXV; ++i) {     /* the same key again, or another sound of the same exclusive group, ends the old one */
        Vox* x = &g_vx[i]; if (x->on && x->ch == ch && x->d == c->dls && !x->fast && ((g->group && x->g->group == g->group) || (!g->self_ok && x->key == key))) { vox_release(x); x->fast = 1; }
    }
    Vox *v = NULL, *steal = &g_vx[0]; float worst = -1;
    for (int i = 0; i < g_nv && !v; ++i) {
        Vox* x = &g_vx[i]; if (!x->on) { v = x; break; }
        float q = (x->rel ? 1000.0f : 0.0f) + (x->st1 ? x->e1 * 5.0f : 0.0f) + (float)(g_age - x->age) * 0.1f; if (q > worst) { worst = q; steal = x; }
    }
    if (!v) { st_stolen++; v = steal; vox_free(v); }
    memset(v, 0, sizeof *v); Wave* w = &c->dls->w[g->wave]; Art* a = &g->art;
    v->on = 1; v->d = c->dls; v->d->o.refs++; v->g = g; v->pcm = w->pcm; v->n = w->n; v->ch = ch; v->key = key; v->owner = owner; v->end = end; v->age = ++g_age; v->fresh = 1;
    v->step0 = (double)w->rate / RATE * pow(2.0, ((key - g->unity) * 100.0 + g->fine) / 1200.0);
    v->amp = (float)(vel * vel) / (127.0f * 127.0f) * db_amp(g->gain_db);
    float at = a->a1 * powf(2.0f, a->a1_vel * (float)vel / 128.0f / 1200.0f), dt = a->d1 * powf(2.0f, a->d1_key * (float)key / 128.0f / 1200.0f);
    v->ka = at > 0.001f ? 1.0f / (at * RATE) : 1.0f; v->kd = dt > 0.001f ? 96.0f / (dt * RATE) : 96.0f;
    if (at <= 0.001f) v->st1 = 1;
    if (a->a2 <= 0.001f) { v->st2 = 1; v->e2 = 1; }
    st_played++;
}
static void vox_mix(Vox* v, float* dry, int n)
{
    Chan* c = &g_ch[v->ch]; Art* a = &v->g->art; float dt = (float)n / RATE, amp;
    /* envelopes: attack linear, decay and release linear in dB (96 dB in the given time) */
    if (v->st1 == 0) { v->e1 += v->ka * (float)n; amp = v->e1; if (v->e1 >= 1) { amp = 1; v->st1 = 1; v->e1 = 0; } }
    else {
        if (v->st1 == 1) { float sus = 96.0f * (1.0f - a->s1); v->e1 += v->kd * (float)n; if (v->e1 >= sus) { v->e1 = sus; v->st1 = 2; } }
        else if (v->st1 == 3) { float r = v->fast ? 0.01f : a->r1 > 0.01f ? a->r1 : 0.01f; v->e1 += 96.0f * dt / r; }
        amp = v->e1 >= 96.0f ? 0.0f : db_amp(-v->e1);
    }
    if (v->st2 == 0) { v->e2 += dt / a->a2; if (v->e2 >= 1) { v->e2 = 1; v->st2 = 1; } }
    else if (v->st2 == 1) { v->e2 -= a->d2 > 0.001f ? dt / a->d2 : 1.0f; if (v->e2 <= a->s2) { v->e2 = a->s2; v->st2 = 2; } }
    else if (v->st2 == 3) { v->e2 -= a->r2 > 0.001f ? dt / a->r2 : 1.0f; if (v->e2 < 0) v->e2 = 0; }
    float lfo = 0; v->t += dt; if (v->t > a->lfo_delay) { v->phase += a->lfo_hz * dt; v->phase -= floorf(v->phase); lfo = sinf(2 * PI_F * v->phase); }
    float cents = c->bend + a->eg2_pitch * v->e2 + lfo * (a->lfo_pitch + a->mod_pitch * c->mod);
    double step = cents != 0 ? v->step0 * pow(2.0, cents / 1200.0) : v->step0;
    float g = amp * v->amp * c->vol * c->vol * c->expr * c->expr, ldb = lfo * (a->lfo_db + a->mod_db * c->mod); if (ldb != 0) g *= db_amp(ldb);
    float pan = c->pan + a->pan; pan = pan < 0 ? 0 : pan > 1 ? 1 : pan; float tl = g * cosf(pan * PI_F / 2), tr = g * sinf(pan * PI_F / 2);
    if (v->fresh) { v->fresh = 0; if (v->st1) { v->gl = tl; v->gr = tr; } }
    float dl = (tl - v->gl) / (float)n, dr = (tr - v->gr) / (float)n, l = v->gl, r = v->gr; double pos = v->pos; const int16_t* s = v->pcm;
    int loop = v->g->loop, over = 0; uint32_t last = loop ? v->g->ls + v->g->ll : v->n, wrap = loop ? v->g->ls : last;   /* s[n] = 0 */
    for (int i = 0; i < n; ++i) {
        if (pos >= last) { if (!loop) { over = 1; break; } do pos -= v->g->ll; while (pos >= last); }
        uint32_t k = (uint32_t)pos; float f = (float)(pos - k); int x0 = s[k], x1 = s[k + 1 < last ? k + 1 : wrap]; float x = (float)x0 + (float)(x1 - x0) * f;
        dry[2 * i] += x * l; dry[2 * i + 1] += x * r; l += dl; r += dr; pos += step;
    }
    v->pos = pos; v->gl = tl; v->gr = tr;
    if (over || (v->st1 >= 2 && v->e1 >= 80.0f)) vox_free(v);                             /* 80 dB down: not audible */
}
/* reverb: 4 damped combs and 2 allpasses per side; the theme's control file gives time, mix and how fast high notes die */
static struct { int on; float in, wet, dry, ms, hf, damp; float buf[12][2400]; int pos[12], len[12]; float lp[8], g[8]; } rv = { 0, 1, 0.316f, 1, 2000, 0.001f };
static void rv_setup(void)
{
    static const int L[12] = { 1557, 1617, 1491, 1422, 1580, 1640, 1514, 1445, 556, 441, 579, 464 };
    for (int i = 0; i < 12; ++i) rv.len[i] = L[i];
    for (int i = 0; i < 8; ++i) rv.g[i] = powf(10.0f, -3.0f * (float)L[i] / RATE * 1000.0f / (rv.ms > 50 ? rv.ms : 50));
    float h = rv.hf < 0.05f ? 0.05f : rv.hf > 1 ? 1 : rv.hf; rv.damp = 0.65f * (1.0f - h);
}
static void rv_mix(const float* dry, float* out, int n)
{
    for (int i = 0; i < n; ++i) {
        float x = (dry[2 * i] + dry[2 * i + 1]) * 0.5f * rv.in * 0.25f;
        for (int s = 0; s < 2; ++s) {
            float y = 0;
            for (int k = 4 * s; k < 4 * s + 4; ++k) {
                float* b = &rv.buf[k][rv.pos[k]]; float o = *b; y += o; rv.lp[k] = o + (rv.lp[k] - o) * rv.damp; *b = x + rv.lp[k] * rv.g[k] + 1e-15f; if (++rv.pos[k] >= rv.len[k]) rv.pos[k] = 0;
            }
            for (int k = 8 + 2 * s; k < 10 + 2 * s; ++k) { float* b = &rv.buf[k][rv.pos[k]]; float o = *b; *b = y + o * 0.5f; y = o - y * 0.5f; if (++rv.pos[k] >= rv.len[k]) rv.pos[k] = 0; }
            out[2 * i + s] += y * rv.wet;
        }
    }
}

/* ---- controller curves ---- */
typedef struct { int on, ch, type, shape, cc, flags; double t0, dur, reset; float a, b, r; uint32_t owner; } Curve;
static Curve* g_cv; static int g_ncv;
static float* ctl_of(int ch, int type, int cc)
{
    Chan* c = &g_ch[ch]; if (type == 3) return &c->bend; if (type != 4) return NULL;
    return cc == 1 ? &c->mod : cc == 7 ? &c->vol : cc == 10 ? &c->pan : cc == 11 ? &c->expr : NULL;
}
static float ctl_val(int type, int cc, float v) { if (type == 3) return (v - 8192.0f) / 8192.0f * 200.0f; return cc == 10 ? (v < 1 ? 0.0f : (v - 1.0f) / 126.0f) : v / 127.0f; }
static float ctl_raw(int type, int cc, float v) { if (type == 3) return v / 200.0f * 8192.0f + 8192.0f; return cc == 10 ? v * 126.0f + 1.0f : v * 127.0f; }
static void curve_start(const Ev* e, int ch, double at, uint32_t owner)
{
    float* p = ctl_of(ch, e->type, e->cc); if (!p) return;
    Curve x = { 1, ch, e->type, e->shape, e->cc, e->flags, at, e->dur, e->reset, e->flags & 2 ? ctl_raw(e->type, e->cc, *p) : e->a, e->b, e->r, owner }; Curve* f = NULL;
    for (int i = 0; i < g_ncv; ++i) { Curve* c = &g_cv[i]; if (c->on && c->ch == ch && c->type == x.type && (x.type == 3 || c->cc == x.cc)) c->on = 0; if (!c->on && !f) f = c; }
    if (f) *f = x; else PUSH(g_cv, g_ncv, x);
}
static void curves_run(void)
{
    for (int i = 0; i < g_ncv; ++i) {
        Curve* c = &g_cv[i]; if (!c->on) continue;
        float *p = ctl_of(c->ch, c->type, c->cc), v; double u = c->dur > 0 ? (g_now - c->t0) / c->dur : 1; if (u < 0) continue;
        if (u >= 1) { v = c->b; if (!(c->flags & 1)) c->on = 0; else if (g_now >= c->t0 + c->dur + c->reset) { v = c->r; c->on = 0; } }
        else if (c->shape == 1) v = c->b;
        else { float x = (float)u; x = c->shape == 2 ? x * x : c->shape == 3 ? 1 - (1 - x) * (1 - x) : c->shape == 4 ? 0.5f - 0.5f * cosf(PI_F * x) : x; v = c->a + (c->b - c->a) * x; }
        *p = ctl_val(c->type, c->cc, v);
    }
}
static void curves_cut(uint32_t owner)
{
    for (int i = 0; i < g_ncv; ++i) { Curve* c = &g_cv[i]; if (c->on && c->owner == owner) { if (c->flags & 1) *ctl_of(c->ch, c->type, c->cc) = ctl_val(c->type, c->cc, c->r); c->on = 0; } }
}

/* ---- the sequencer ---- */
typedef struct { CmdTrack* ct; StyTrack* st; int ci; Style* sty; Pat* pat; double p0, plen; Ev* ev; int nev, i; } Player;
typedef struct MState {                  /* a queued or playing segment; segment position = clock - base */
    Seg* s; void* user; uint32_t id; int primary, playing, almost; double base, at, stop; uint32_t rep; Player* pl; int npl, ib, im, ie; uint8_t map[NPC], muted[NPC]; struct MState* next;
} MState;
static MState* g_st; static uint32_t g_ids;
static MNotify g_nq[256]; static uint32_t g_nw, g_nr;
static int g_log = -1;
static void notify(int opt, MState* s) { if (s->user && g_nw - g_nr < 256) g_nq[g_nw++ & 255] = (MNotify){ opt, s->user }; }
int mus_notify(MNotify* n) { lk(); int r = g_nr != g_nw; if (r) *n = g_nq[g_nr++ & 255]; ulk(); return r; }

static Style* style_at(StyTrack* st, double t) { Style* y = NULL; if (st) for (int i = 0; i < st->ns; ++i) if (!i || st->s[i].t <= t) y = st->s[i].s; return y; }
static Style* seg_style(Seg* s, double t) { Style* y = s->mstyle; for (int i = 0; i < s->nst && !y; ++i) y = style_at(&s->st[i], t); return y; }
static Sig seg_sig(Seg* s, double t, double* from)
{
    *from = 0; Sig r = { 4, 4, 4 }; int have = 0;
    for (int i = 0; i < s->nsg; ++i) if (!i || s->sg[i].t <= t) { r = s->sg[i].s; *from = s->sg[i].t; have = 1; }
    if (!have) { Style* y = seg_style(s, t); if (y) r = y->sig; }
    return r;
}
static double seg_bpm(Seg* s, double t)
{
    double b = 0; for (int i = 0; i < s->ntp; ++i) if (!i || s->tp[i].t <= t) b = s->tp[i].bpm;
    if (b <= 0) { Style* y = seg_style(s, t); if (y) b = y->tempo; }
    return b;
}
/* music value -> MIDI key. The game's segments have no chord track, so DirectMusic's default chord applies: C major 7 */
static int g_root = 0;                   /* the chord's root: with 0, 99.5% of the notes hit a key their instrument has, with 12 only 74% (tests/imports/unit_music.c) */
static int midi_key(int v, int mode)
{
    static const int CH[4] = { 0, 4, 7, 11 }, SC[7] = { 0, 2, 4, 5, 7, 9, 11 };
    if (!(mode & 0x0f)) return v & 0x7f;
    int oct = v >> 12 & 15, c = v >> 8 & 15, s = v >> 4 & 15, acc = v & 15, k = 0; if (acc & 8) acc -= 16; if (oct >= 14) oct -= 16;
    if (mode & 8) {
        k = 12 * (c / 4) + CH[c & 3];
        if (mode & 4) { int o = k / 12, r = k % 12, i = 0; while (i < 7 && SC[i] < r) ++i; i += s; k = 12 * (o + i / 7) + SC[i % 7]; }
    }
    else if (mode & 4) { s += 2 * c; k = 12 * (s / 7) + SC[s % 7]; }
    return k + 12 * oct + acc + g_root;
}
#define CHOICES 0x1fffffffu              /* a variation without any chord bit is switched off (0x20000000 in the game's files) */
static void pat_start(Player* p, double at)         /* (re)starts p->pat at segment time `at`: picks the variations, lists its events */
{
    Pat* t = p->pat; int locks[256]; memset(locks, -1, sizeof locks); p->p0 = at; p->plen = meas_len(t->sig) * t->measures; p->nev = p->i = 0;
    for (int i = 0; i < t->np; ++i) {
        PRef* r = &t->p[i]; Part* q = &p->sty->part[r->part]; int en[32], n = 0, v;
        for (int k = 0; k < 32; ++k) if (q->choice[k] & CHOICES) en[n++] = k;
        if (!n) continue;
        if (r->lock && locks[r->lock] >= 0 && q->choice[locks[r->lock]] & CHOICES) v = locks[r->lock];
        else {
            int j = -1; for (int k = 0; k < n; ++k) if (en[k] == r->last) j = k;
            if (r->rnd == 0) j = (j + 1) % n; else if (r->rnd == 2) j = j < 0 ? rnd(n) : (j + 1) % n; else if (r->rnd >= 3 && n > 1 && j >= 0) j = (j + 1 + rnd(n - 1)) % n; else j = rnd(n);
            v = en[j]; if (r->lock) locks[r->lock] = v;
        }
        r->last = v; double beat = beat_len(q->sig), plen = meas_len(q->sig) * q->measures; uint32_t bit = 1u << v, gb = (uint32_t)q->sig.grids;
        for (double o = 0; o < p->plen - 0.5; o += plen) {                             /* a part shorter than the pattern repeats */
            for (int k = 0; k < q->nn; ++k) {
                SNote* x = &q->n[k]; if (!(x->var & bit)) continue; Ev e; memset(&e, 0, sizeof e);
                e.t = o + (x->grid / gb) * beat + (x->grid % gb) * beat / gb + x->ofs; if (e.t < 0) e.t = 0; if (e.t >= p->plen) continue;
                e.ch = (int)r->ch; e.dur = (float)x->dur; e.a = (int16_t)midi_key(x->value, x->mode & 16 ? q->mode : x->mode); e.b = (int16_t)x->vel; PUSH(p->ev, p->nev, e);
            }
            for (int k = 0; k < q->nc; ++k) {
                SCurve* x = &q->c[k]; if (!(x->var & bit)) continue; Ev e; memset(&e, 0, sizeof e);
                e.t = o + (x->grid / gb) * beat + (x->grid % gb) * beat / gb + x->ofs; if (e.t < 0) e.t = 0; if (e.t >= p->plen) continue;
                e.kind = 1; e.ch = (int)r->ch; e.dur = (float)x->dur; e.reset = (float)x->reset; e.a = (int16_t)x->a; e.b = (int16_t)x->b; e.r = (int16_t)x->r;
                e.type = (uint8_t)x->type; e.shape = (uint8_t)x->shape; e.cc = (uint8_t)x->cc; e.flags = (uint8_t)x->flags; PUSH(p->ev, p->nev, e);
            }
        }
    }
    if (p->nev) qsort(p->ev, (size_t)p->nev, sizeof(Ev), ev_cmp);
}
static void pat_pick(MState* s, Player* p, double at)    /* the pattern for the current command, at segment time `at` */
{
    p->pat = NULL; if (s->s->mpat >= 0) { p->sty = s->s->mstyle; p->pat = &p->sty->pat[s->s->mpat]; pat_start(p, at); return; }
    if (p->ci < 0) return;
    p->sty = style_at(p->st, at); if (!p->sty) return;
    int g = p->ct->c[p->ci].groove, n = 0, best = -1; double room = (p->ci + 1 < p->ct->nc ? p->ct->c[p->ci + 1].t : s->s->length) - at, bl = 0;
    int gap = 1000;                                  /* no pattern for this groove level: the nearest level (two Predator segments ask for 31 of a style that only has 1) */
    for (int i = 0; i < p->sty->npat; ++i) { Pat* q = &p->sty->pat[i]; int d = q->emb ? 1000 : g < q->lo ? q->lo - g : g > q->hi ? g - q->hi : 0; if (d < gap) { gap = d; } }
    if (gap && gap < 1000) { int up = 1; for (int i = 0; i < p->sty->npat; ++i) if (!p->sty->pat[i].emb && p->sty->pat[i].hi == g - gap) up = 0; g += up ? gap : -gap; }
    for (int i = 0; i < p->sty->npat; ++i) {          /* the longest one that fits before the next command, at random between equals */
        Pat* q = &p->sty->pat[i]; if (q->emb || g < q->lo || g > q->hi) continue;
        double l = meas_len(q->sig) * q->measures; if (l > room + 1) l = 1 / l;
        if (best < 0 || l > bl + 1e-9) { best = i; bl = l; n = 1; } else if (l > bl - 1e-9 && rnd(++n) == 0) best = i;
    }
    if (best < 0) { if (g) st_nopat++; return; }
    p->pat = &p->sty->pat[best]; pat_start(p, at);
}
static void ev_fire(MState* s, const Ev* e, double at)   /* at = music time */
{
    int ch = e->ch; if (s->muted[ch]) return;
    ch = s->map[ch]; if (e->kind == 0) note_on(ch, e->a, e->b, at + e->dur, s->id); else curve_start(e, ch, at, s->id);
}
static void state_seek(MState* s, double pos)
{
    Seg* g = s->s; s->im = s->ib = s->ie = 0; for (int i = 0; i < NPC; ++i) { s->map[i] = (uint8_t)i; s->muted[i] = 0; }
    while (s->ie < g->nev && g->ev[s->ie].t < pos) s->ie++;
    for (int i = 0; i < s->npl; ++i) {
        Player* p = &s->pl[i]; p->ci = -1; if (p->ct) for (int k = 0; k < p->ct->nc; ++k) if (p->ct->c[k].t <= pos) p->ci = k;
        double t0 = p->ci >= 0 ? p->ct->c[p->ci].t : 0; pat_pick(s, p, t0); if (!p->pat) continue;
        if (pos > t0 + p->plen) p->p0 += floor((pos - t0) / p->plen) * p->plen;
        while (p->i < p->nev && p->p0 + p->ev[p->i].t < pos) p->i++;
    }
}
static void band_apply(Band* b)
{
    for (int i = 0; i < b->n; ++i) {
        BandIn* x = &b->in[i]; Chan* c = &g_ch[x->ch];
        if (x->flags & 1) { if (x->in) x->dls->o.refs++; if (c->dls) unref(&c->dls->o); c->dls = x->in ? x->dls : NULL; c->in = x->in; c->transpose = 0; }
        if (x->flags & 0x20) c->pan = ctl_val(4, 10, (float)x->pan);
        if (x->flags & 0x40) c->vol = (float)x->vol / 127.0f;
        if (x->flags & 0x80) c->transpose = x->transpose;
    }
}
static void state_run(MState* s, double to)              /* plays what is due before segment time `to` */
{
    Seg* g = s->s;
    while (s->ib < g->nb && g->b[s->ib].t < to) band_apply(g->b[s->ib++].b);
    while (s->im < g->nm && g->m[s->im].t < to) { Mute* m = &g->m[s->im++]; s->muted[m->ch] = m->map >= NPC; s->map[m->ch] = (uint8_t)(m->map >= NPC ? m->ch : m->map); }
    while (s->ie < g->nev && g->ev[s->ie].t < to) { Ev* e = &g->ev[s->ie++]; ev_fire(s, e, s->base + e->t); }
    for (int i = 0; i < s->npl; ++i) {
        Player* p = &s->pl[i];
        for (int guard = 0; guard < 64; ++guard) {
            double nc = p->ct && p->ci + 1 < p->ct->nc ? p->ct->c[p->ci + 1].t : 1e18, ne = p->pat ? p->p0 + p->plen : 1e18, nb = nc < ne ? nc : ne, lim = nb < to ? nb : to;
            while (p->pat && p->i < p->nev && p->p0 + p->ev[p->i].t < lim) { Ev* e = &p->ev[p->i++]; ev_fire(s, e, s->base + p->p0 + e->t); }
            if (nb >= to) break;
            if (nc <= nb) p->ci++;
            pat_pick(s, p, nb);
        }
    }
}
static double seg_end(MState* s) { Seg* g = s->s; return s->rep && g->le ? g->le : g->length; }
static void state_free(MState* s) { for (int i = 0; i < s->npl; ++i) free(s->pl[i].ev); free(s->pl); unref(&s->s->o); free(s); }
static void drop(MState** pp) { MState* s = *pp; *pp = s->next; state_free(s); }
static void state_cut(MState* s)                         /* stopped before its end: its notes stop too */
{
    if (s->playing) { for (int i = 0; i < MAXV; ++i) if (g_vx[i].on && g_vx[i].owner == s->id) vox_release(&g_vx[i]); curves_cut(s->id); }
    notify(4, s);
}
static MState* primary(void) { for (MState* s = g_st; s; s = s->next) if (s->primary && s->playing) return s; return NULL; }
/* next measure / beat / grid boundary of the primary segment, never after its end; now if there is none */
static double boundary(uint32_t fl, Seg* g)
{
    MState* s = primary(); if (fl & 0x4000) fl = g ? g->res : 0;
    if (!s || !(fl & 0x3800)) return g_now;
    double pos = g_now - s->base, from; Sig q = seg_sig(s->s, pos, &from); double u = fl & 0x2000 ? meas_len(q) : fl & 0x1000 ? beat_len(q) : beat_len(q) / q.grids;
    double t = from + ceil((pos - from) / u - 1e-6) * u; for (int i = 0; i < s->s->nsg; ++i) if (s->s->sg[i].t > pos && s->s->sg[i].t < t) t = s->s->sg[i].t;
    if (!s->rep && t > s->s->length) t = s->s->length;
    return s->base + t;
}
static void seg_log(const char* what, MState* s, double at)
{
    if (g_log > 0) fprintf(stderr, "[music]  %s '%s'%s at %.0f (now %.0f, %.1f bpm)\n", what, mus_name(&s->s->o), s->primary ? "" : " (secondary)", at, g_now, g_bpm);
}
int mus_play(MObj* o, uint32_t fl, void* user, uint32_t* start)
{
    if (!o || o->kind != MK_SEG) return 0;
    if (g_log < 0) { const char* e = getenv("AVP2_MUSLOG"); g_log = e && atoi(e); }
    Seg* g = (Seg*)o; MState* s = calloc(1, sizeof *s); lk();
    o->refs++; s->s = g; s->user = user; s->id = ++g_ids; s->primary = !(fl & 0x280); s->rep = g->repeats; s->stop = 1e18; s->at = boundary(fl, g);
    MState* p = primary(); if (fl & 0x100 && s->primary && p) s->at = p->base + seg_end(p);
    s->npl = g->mpat >= 0 ? 1 : g->nct; s->pl = calloc((size_t)s->npl + 1, sizeof(Player));
    if (g->mpat < 0) for (int i = 0; i < g->nct; ++i) { s->pl[i].ct = &g->ct[i]; for (int k = 0; k < g->nst && !s->pl[i].st; ++k) if (g->st[k].group & g->ct[i].group) s->pl[i].st = &g->st[k]; }
    if (s->primary) for (MState** pp = &g_st; *pp;) { MState* q = *pp; if (q->primary && !q->playing && q->at >= s->at - 0.5) { notify(4, q); drop(pp); } else pp = &q->next; }
    MState** pp = &g_st; while (*pp) pp = &(*pp)->next;
    *pp = s; if (start) *start = (uint32_t)s->at;
    seg_log("queued", s, s->at); ulk(); return 1;
}
void mus_stop(MObj* o, void* user, uint32_t fl)
{
    lk(); double t = boundary(fl, (Seg*)o);
    for (MState* s = g_st; s; s = s->next) if ((!o || &s->s->o == o) && (!user || s->user == user)) { if (t < s->stop) s->stop = t; seg_log("stop", s, t); }
    ulk();
}
int mus_playing(MObj* o, void* user)
{
    lk(); int r = 0; for (MState* s = g_st; s; s = s->next) r |= s->playing && g_now < s->stop && (!o || &s->s->o == o) && (!user || s->user == user);
    ulk(); return r;
}
void mus_set_volume(int cb) { lk(); g_vol = cb <= -9600 ? 0.0f : powf(10.0f, (float)cb / 2000.0f); ulk(); }
void mus_set_voices(int n) { lk(); g_nv = n < 16 ? 16 : n > MAXV ? MAXV : n; ulk(); }
void mus_set_reverb(int on, float in_db, float mix_db, float ms, float hf)
{
    lk(); rv.on = on; rv.in = db_amp(in_db > 0 ? 0 : in_db); rv.wet = db_amp(mix_db > 0 ? 0 : mix_db); rv.dry = sqrtf(1.0f - rv.wet * rv.wet); rv.ms = ms; rv.hf = hf; rv_setup(); ulk();
}
uint32_t mus_clock(void) { lk(); uint32_t r = (uint32_t)g_now; ulk(); return r; }

#define STEP 64                          /* frames per sequencer and envelope step (1.3 ms) */
static void seq_start(MState* s)         /* a primary segment takes over from the one that plays */
{
    if (s->primary) for (MState** q = &g_st; *q;) {
        MState* x = *q; if (x == s || !x->primary || !x->playing) { q = &x->next; continue; }
        double end = seg_end(x); if (!x->rep && x->base + end <= s->at + 1.0) { state_run(x, end); seg_log("end", x, x->base + end); notify(1, x); } else { seg_log("cut", x, s->at); state_cut(x); }
        drop(q);
    }
    double b = seg_bpm(s->s, s->s->start); if (s->primary && b > 0) g_bpm = b;
    if (s->at < g_now - 1) s->at = g_now;
    s->playing = 1; s->base = s->at - s->s->start; state_seek(s, s->s->start); notify(0, s); seg_log("start", s, s->at);
}
static void seq_step(double to)          /* music time g_now .. to */
{
    for (MState** pp = &g_st; *pp;) {     /* stops and starts first, so a new segment's bands win over the old one's */
        MState* s = *pp;
        if (s->stop < to) { seg_log("stopped", s, s->stop); state_cut(s); drop(pp); }
        else if (!s->playing && s->at < to) { seq_start(s); pp = &g_st; }
        else pp = &s->next;
    }
    for (MState** pp = &g_st; *pp;) {
        MState* s = *pp; if (!s->playing) { pp = &s->next; continue; }
        double b = to - s->base, end = seg_end(s); if (s->primary) { double q = seg_bpm(s->s, b); if (q > 0) g_bpm = q; }
        if (b < end) {
            state_run(s, b);
            if (!s->almost && !s->rep) {  /* about a second ahead, less than a measure: the game then queues the next one at the next measure */
                double from, left = end - b, m = meas_len(seg_sig(s->s, b, &from)) * 0.98, ahead = g_bpm / 60.0 * QN; if (left < (ahead < m ? ahead : m)) { s->almost = 1; notify(2, s); }
            }
            pp = &s->next; continue;
        }
        state_run(s, end);
        if (s->rep) {
            if (s->rep != 0xffffffffu) s->rep--;
            double ls = s->s->ls; s->base += end - ls; notify(3, s); state_seek(s, ls); while (s->ib < s->s->nb && s->s->b[s->ib].t < ls) s->ib++;
            state_run(s, to - s->base); pp = &s->next; continue;
        }
        if (!s->almost) notify(2, s);
        seg_log("end", s, s->base + end); notify(1, s); drop(pp);                        /* its notes ring on */
    }
}
void mus_mix(float* acc, int frames)
{
    static float dry[2 * STEP], mix[2 * STEP]; static int init; uint64_t t0 = now_us(); lk();
    if (!init) { init = 1; rv_setup(); for (int i = 0; i < NPC; ++i) { g_ch[i].vol = 100.0f / 127.0f; g_ch[i].expr = 1; g_ch[i].pan = 0.5f; } }
    for (int at = 0; at < frames; at += STEP) {
        int n = frames - at < STEP ? frames - at : STEP; double to = g_now + g_bpm / 60.0 * QN * n / RATE; uint32_t on = 0;
        seq_step(to); g_now = to; curves_run(); memset(dry, 0, sizeof dry); memset(mix, 0, sizeof mix);
        for (int i = 0; i < MAXV; ++i) if (g_vx[i].on) { Vox* v = &g_vx[i]; ++on; if (!v->rel && g_now >= v->end) vox_release(v); vox_mix(v, dry, n); }
        if (on > st_peakv) st_peakv = on;
        if (rv.on) rv_mix(dry, mix, n);
        float d = rv.on ? rv.dry : 1, dv = (g_vol - g_volc) / (float)n, v = g_volc;
        for (int i = 0; i < n; ++i, v += dv) for (int s = 0; s < 2; ++s) { float x = (dry[2 * i + s] * d + mix[2 * i + s]) * v; acc[2 * (at + i) + s] += x; if (x < 0) x = -x; if (x > st_peak) st_peak = x; }
        g_volc = g_vol;
    }
    ulk(); g_us += now_us() - t0; g_frames += (uint64_t)frames;
}
void mus_log(void)
{
    lk(); MState* p = primary(); uint32_t on = 0; for (int i = 0; i < MAXV; ++i) on += (uint32_t)g_vx[i].on;
    if (p || st_notes) fprintf(stderr, "[music]  '%s' %.0f of %u, %.0f bpm; %u voices (peak %u); %u notes: %u played, %u without instrument, %u outside its keys, %u voices stolen; %u commands without pattern, peak %.0f, %.1f%% of a core\n",
        p ? mus_name(&p->s->o) : "-", p ? g_now - p->base : 0.0, p ? p->s->length : 0, g_bpm, on, st_peakv, st_notes, st_played, st_noinst, st_nokey, st_stolen, st_nopat, st_peak, g_frames ? (double)g_us * RATE / ((double)g_frames * 10000.0) : 0.0);
    st_notes = st_played = st_noinst = st_nokey = st_stolen = st_nopat = st_peakv = 0; st_peak = 0; g_us = g_frames = 0; ulk();
}
