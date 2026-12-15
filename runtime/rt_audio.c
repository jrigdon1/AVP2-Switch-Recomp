// Miles Sound System (mss32.dll) for the recompiled game: samples and streams mixed by a host thread.
// The game's thread only records what to play (under a lock); decoding (PCM, IMA ADPCM, MP3) and mixing run on the
// platform layer's audio thread, which calls rt_audio_mix (rt_host_audio_start: waveOut on Windows, audout on Switch).
// No 3D provider is offered: the engine then computes distance, direction and pan itself and plays 3D sounds as
// ordinary samples / streams (CSoundInstance::UpdateOutput). Miles functions not listed here stay "returns 0" stubs.
// Volume and pan follow mss32.dll: sample volume * master / 127, then a pan table min(2 i, 128) per side.
// Environment: AVP2_NOSOUND=1 = no audio device; AVP2_SNDLOG=1 = log every started sound; AVP2_SNDDUMP=<file.wav> = also
// write the mix to a file.
#include "rt.h"
#include "rt_host.h"
#include "rt_music.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define MINIMP3_IMPLEMENTATION
#include "../third_party/minimp3/minimp3.h"
#ifdef _WIN32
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
#define IMP(name) static uint32_t imp_##name(CPU* c)
#define UNUSED (void)c
#define RATE RT_AUDIO_RATE

int rt_file_where(uint32_t h, char* path, size_t n, uint32_t* pos);      /* rt_files.c: host path + position of a guest file handle */

enum { T_PCM = 1, T_IMA = 0x11, T_MP3 = 0x55 };
enum { ST_DONE = 2, ST_PLAYING = 4, ST_STOPPED = 8 };
#define PCM_MAX 8192                   /* decoded samples per block (all channels) */
#define WIN (64u << 10)                /* bytes of a stream held in memory */

/* one sound's data: a WAV data chunk in guest memory or in a file */
typedef struct {
    int tag, ch, bits, rate; uint32_t block, avg, len, frames;       /* frames: length in sample frames */
    const uint8_t* mem;                                                /* in memory, or */
    FILE* f; uint32_t fpos; uint8_t* win; uint32_t woff, wlen;         /* in a file: window of the data chunk */
} Src;
typedef struct {
    int used, stream, status, type, vol, pan, rate, loops; uint32_t user[8];
    Src s; uint32_t lstart, lend;                                      /* loop block in bytes; lend 0xffffffff = the end */
    uint32_t off, fpos, skip;                                          /* next byte to decode; frame number of pcm[0]; frames to drop after a seek */
    int n, i, pch; int16_t pcm[PCM_MAX];                               /* decoded block: n frames, i = next */
    uint32_t frac; int l0, r0, l1, r1, primed; float gl, gr; int snap;
    mp3dec_t mp3;
} Voice;
#define NS 128
#define NT 32
static Voice* g_v[NS + NT];
#define H_SAMPLE 0x5A000000u
#define H_DRIVER 0x5B000010u
static int g_open, g_dev, g_paused, g_master = 127, g_log;
static uint32_t g_pref[64];
static FILE* g_dump; static uint32_t g_dumped;
static uint64_t g_mixus, g_mixframes; static uint32_t g_started[3], g_peak, g_clipped, g_bad;
static uint32_t g_unp_n, g_unp_ms; static uint64_t g_unp_us, g_unp_max;      /* whole-file decompression, on the game's thread */

/* ---- data access ---- */
static const uint8_t* src_at(Src* s, uint32_t off, uint32_t want, uint32_t* avail)
{
    if (off >= s->len) { *avail = 0; return NULL; }
    if (want > s->len - off) want = s->len - off;
    if (s->mem) { *avail = s->len - off; return s->mem + off; }
    if (!s->win) { *avail = 0; return NULL; }
    if (off < s->woff || off + want > s->woff + s->wlen) {
        uint32_t n = s->len - off; if (n > WIN) n = WIN;
        s->woff = off; s->wlen = fseek(s->f, (long)(s->fpos + off), SEEK_SET) ? 0 : (uint32_t)fread(s->win, 1, n, s->f);
    }
    *avail = s->woff + s->wlen - off; return s->win + (off - s->woff);
}
/* stream files stay open, one per path: only used under the lock */
static FILE* file_for(const char* path)
{
    static struct { char p[600]; FILE* f; } t[24]; static int n;
    for (int i = 0; i < n; ++i) if (!strcmp(t[i].p, path)) return t[i].f;
    FILE* f = fopen(path, "rb"); if (!f) return NULL;
    setvbuf(f, NULL, _IONBF, 0);
    if (n == 24) { fclose(f); return NULL; }
    snprintf(t[n].p, sizeof t[n].p, "%s", path); t[n++].f = f; return f;
}
static uint32_t rd16(const uint8_t* p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t ima_spb(const Src* s) { return s->block > 4u * (uint32_t)s->ch ? (s->block / (uint32_t)s->ch - 4u) * 2u + 1u : 0u; }
static int src_ok(Src* s)              /* checks the format, works out the length */
{
    if (s->ch < 1 || s->ch > 2 || s->rate < 1000 || s->rate > 200000) return 0;
    if (s->tag == T_PCM && (s->bits == 8 || s->bits == 16)) { s->block = (uint32_t)(s->ch * s->bits / 8); s->frames = s->len / s->block; return 1; }
    if (s->tag == T_IMA) {
        uint32_t spb = ima_spb(s); if (!spb || spb * (uint32_t)s->ch > PCM_MAX) return 0;
        uint32_t f = s->len / s->block * spb, r = s->len % s->block; if (r > 4u * (uint32_t)s->ch) f += (r / (uint32_t)s->ch - 4u) * 2u + 1u;
        if (!s->frames || s->frames > f) s->frames = f; return 1;
    }
    if (s->tag == T_MP3) { if (!s->avg) return 0; s->frames = (uint32_t)((uint64_t)s->len * (uint32_t)s->rate / s->avg); return 1; }
    return 0;
}
/* parse a WAV header: in guest memory (p) or a file at fpos */
static int wav_open(Src* s, const uint8_t* p, FILE* f, uint32_t fpos)
{
    uint8_t h[40]; uint32_t at = 12, end; memset(s, 0, sizeof *s);
#define GET(o, n) (p ? (memcpy(h, p + (o), (n)), 1) : (!fseek(f, (long)(fpos + (o)), SEEK_SET) && fread(h, 1, (n), f) == (n)))
    if (!GET(0, 12) || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return 0;
    end = rd32(h + 4) + 8u;
    while (at + 8 <= end) {
        if (!GET(at, 8)) return 0;
        uint32_t id = rd32(h), n = rd32(h + 4);
        if (id == 0x20746d66u) {       /* "fmt " */
            if (n < 16 || !GET(at + 8, 16)) return 0;
            s->tag = (int)rd16(h); s->ch = (int)rd16(h + 2); s->rate = (int)rd32(h + 4); s->avg = rd32(h + 8); s->block = rd16(h + 12); s->bits = (int)rd16(h + 14);
        } else if (id == 0x74636166u && n >= 4) { if (GET(at + 8, 4)) s->frames = rd32(h); }       /* "fact" */
        else if (id == 0x61746164u) {  /* "data" */
            s->len = n; s->fpos = fpos + at + 8; s->mem = p ? p + at + 8 : NULL; s->f = f;
            return s->tag && src_ok(s);
        }
        at += 8 + n + (n & 1u);
    }
    return 0;
#undef GET
}

/* ---- decoding: one block into v->pcm ---- */
static const int16_t ima_step[89] = { 7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
static const int8_t ima_idx[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
static int ima_block(const uint8_t* p, uint32_t n, int ch, int16_t* out)      /* -> frames */
{
    if (n < 4u * (uint32_t)ch) return 0;
    int frames = 1 + (int)(n / (uint32_t)ch - 4u) / (ch == 2 ? 4 : 1) * (ch == 2 ? 8 : 2);
    for (int k = 0; k < ch; ++k) {
        int pr = (int16_t)rd16(p + 4 * k), ix = p[4 * k + 2]; if (ix > 88) ix = 88;
        const uint8_t* q = p + 4 * ch + 4 * k; int16_t* o = out + k; *o = (int16_t)pr; o += ch;
        for (int i = 0; i < frames - 1; ++i) {
            int by = ch == 2 ? (i >> 3) * 8 + ((i & 7) >> 1) : i >> 1, d = q[by] >> ((i & 1) * 4) & 15, st = ima_step[ix], e = st >> 3;
            if (d & 1) e += st >> 2; if (d & 2) e += st >> 1; if (d & 4) e += st;
            pr += d & 8 ? -e : e; if (pr > 32767) pr = 32767; if (pr < -32768) pr = -32768;
            ix += ima_idx[d & 7]; if (ix < 0) ix = 0; if (ix > 88) ix = 88;
            *o = (int16_t)pr; o += ch;
        }
    }
    return frames;
}
static int decode(Voice* v)            /* 1 = a block was decoded, 0 = end of the data */
{
    Src* s = &v->s; uint32_t av; v->fpos += (uint32_t)v->n; v->n = v->i = 0; v->pch = s->ch;
    if (s->tag == T_PCM) {
        uint32_t want = 2048u * s->block; const uint8_t* p = src_at(s, v->off, want, &av); if (!p) return 0;
        uint32_t n = (av < want ? av : want) / s->block; if (!n) return 0;
        if (s->bits == 16) memcpy(v->pcm, p, n * s->block); else for (uint32_t i = 0; i < n * s->block; ++i) v->pcm[i] = (int16_t)((p[i] - 128) * 256);
        v->n = (int)n; v->off += n * s->block;
    } else if (s->tag == T_IMA) {
        const uint8_t* p = src_at(s, v->off, s->block, &av); if (!p) return 0;
        if (av > s->block) av = s->block;
        v->n = ima_block(p, av, s->ch, v->pcm); v->off += av; if (!v->n) return 0;
    } else {
        for (int tries = 0; tries < 64; ++tries) {
            const uint8_t* p = src_at(s, v->off, 8192, &av); if (!p) return 0;
            mp3dec_frame_info_t fi; int n = mp3dec_decode_frame(&v->mp3, p, (int)av, v->pcm, &fi);
            v->off += (uint32_t)fi.frame_bytes;
            if (n) { v->n = n; v->pch = fi.channels; break; }
            if (!fi.frame_bytes) return 0;
        }
        if (!v->n) return 0;
    }
    if (v->skip) { uint32_t k = v->skip < (uint32_t)v->n ? v->skip : (uint32_t)v->n; v->i = (int)k; v->skip -= k; }
    return 1;
}
static void seek_frame(Voice* v, uint32_t f)
{
    Src* s = &v->s; if (f > s->frames) f = s->frames;
    v->n = v->i = 0; v->skip = 0; v->fpos = f;
    if (s->tag == T_PCM) v->off = f * s->block;
    else if (s->tag == T_IMA) { uint32_t spb = ima_spb(s), b = f / spb; v->off = b * s->block; v->skip = f - b * spb; v->fpos = b * spb; }
    else { v->off = s->frames ? (uint32_t)((uint64_t)s->len * f / s->frames) : 0; mp3dec_init(&v->mp3); }
}
static uint32_t byte_frame(const Src* s, uint32_t b)
{
    if (b >= s->len) return s->frames;
    if (s->tag == T_PCM) return b / s->block;
    return (uint32_t)((uint64_t)s->frames * b / s->len);
}
static int next_frame(Voice* v, int* l, int* r)      /* next source frame; 0 = the sound is over */
{
    for (int guard = 0; guard < 8; ++guard) {
        uint32_t le = v->lend == 0xffffffffu ? 0xffffffffu : byte_frame(&v->s, v->lend);
        int more = v->fpos + (uint32_t)v->i < le;
        while (more && v->i >= v->n) more = decode(v);
        if (more) {
            const int16_t* p = v->pcm + v->i++ * v->pch; *l = p[0]; *r = v->pch == 2 ? p[1] : p[0];
            return 1;
        }
        if (v->loops == 1) return 0;
        if (v->loops > 1) v->loops--;
        uint32_t ls = byte_frame(&v->s, v->lstart); if (ls >= le || ls >= v->s.frames) return 0;
        seek_frame(v, ls);
    }
    return 0;
}

/* ---- MP3 files the game wants unpacked whole (speech): the game's thread unpacks the start, the audio thread the rest,
   many times faster than it is played. The buffer already has its final size, the part still missing is silence. ---- */
typedef struct { uint32_t g, off, at, end; uint32_t len; uint8_t* src; int busy; mp3dec_t d; } Job;
#define NJ 32
static Job* g_job[NJ];
static int job_step(Job* j, int frames)              /* 1 = finished */
{
    static __thread int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    while (frames-- > 0) {
        mp3dec_frame_info_t fi; if (j->off >= j->len) return 1;
        int n = mp3dec_decode_frame(&j->d, j->src + j->off, (int)(j->len - j->off), pcm, &fi);
        if (!fi.frame_bytes) return 1;
        j->off += (uint32_t)fi.frame_bytes; uint32_t k = (uint32_t)(n * fi.channels) * 2u; if (k > j->end - j->at) k = j->end - j->at;
        memcpy(g_mem + j->at, pcm, k); j->at += k;
    }
    return 0;
}
static void job_free(Job* j) { free(j->src); free(j); }
static void jobs_run(void)             /* audio thread, after each mix: a slice of every open job, outside the lock */
{
    for (int i = 0; i < NJ; ++i) {
        lk(); Job* j = g_job[i]; if (j) j->busy = 1; ulk();
        if (!j) continue;
        int done = job_step(j, 8);
        lk(); j->busy = 0; if (done) g_job[i] = NULL; ulk();
        if (done) job_free(j);
    }
}
static void job_cancel(uint32_t g)     /* the game frees a buffer */
{
    lk();
    for (int i = 0; i < NJ; ++i) while (g_job[i] && g_job[i]->g == g) {
        if (!g_job[i]->busy) { job_free(g_job[i]); g_job[i] = NULL; } else { ulk(); usleep(200); lk(); }
    }
    ulk();
}

/* ---- mixer ---- */
static float pan_gain(int vol, int i) { int t = 2 * i; if (t > 128) t = 128; return (float)(vol * t) / 16384.0f; }
static void mix_voice(Voice* v, float* acc, int n)
{
    int vol = v->vol * g_master / 127, pan = v->pan; if (vol > 127) vol = 127;
    float tl = pan_gain(vol, 127 - pan), tr = pan_gain(vol, pan);
    if (v->snap) { v->gl = tl; v->gr = tr; v->snap = 0; }
    float dl = (tl - v->gl) / (float)n, dr = (tr - v->gr) / (float)n;     /* volume changes spread over the block: no clicks */
    uint32_t step = (uint32_t)(((uint64_t)(uint32_t)v->rate << 16) / RATE);
    if (!v->primed) {
        if (!next_frame(v, &v->l1, &v->r1)) { v->status = ST_DONE; return; }
        v->l0 = v->l1; v->r0 = v->r1; v->frac = 0x10000u; v->primed = 1;
    }
    for (int k = 0; k < n; ++k) {
        while (v->frac >= 0x10000u) {
            v->frac -= 0x10000u; v->l0 = v->l1; v->r0 = v->r1;
            if (!next_frame(v, &v->l1, &v->r1)) { v->status = ST_DONE; return; }
        }
        float f = (float)v->frac * (1.0f / 65536.0f);
        v->gl += dl; v->gr += dr;
        acc[2 * k] += ((float)v->l0 + (float)(v->l1 - v->l0) * f) * v->gl;
        acc[2 * k + 1] += ((float)v->r0 + (float)(v->r1 - v->r0) * f) * v->gr;
        v->frac += step;
    }
}
/* Peak limiter: the mix is delayed by LIM_N frames; the gain drops to LIM_MAX / peak over that time, so a loud moment is turned down before it
   arrives instead of being cut off, and comes back over about a quarter of a second. Both sides get the same gain. Below LIM_MAX nothing changes. */
#define LIM_N 64                       /* 1.3 ms */
#define LIM_MAX 32000.0f
static float g_lim_d[2 * LIM_N], g_lim_p[LIM_N], g_lim_g[LIM_N], g_lim_env = 1.0f, g_lim_min = 1.0f; static double g_lim_sum = LIM_N; static int g_lim_i;
static void limit(float* a, int n)
{
    static int init; if (!init) { init = 1; for (int i = 0; i < LIM_N; ++i) g_lim_g[i] = 1.0f; }
    static float hold_peak; static int hold;                            /* loudest frame of the last LIM_N */
    for (int k = 0; k < n; ++k) {
        float l = a[2 * k], r = a[2 * k + 1], p = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r); int i = g_lim_i;
        if (p > (float)g_peak) g_peak = (uint32_t)p;
        g_lim_p[i] = p;
        if (p >= hold_peak) { hold_peak = p; hold = LIM_N; }
        else if (--hold <= 0) {                                         /* it left the window: look for the next one */
            hold_peak = 0; for (int j = 1; j <= LIM_N; ++j) { float q = g_lim_p[(i + j) % LIM_N]; if (q >= hold_peak) { hold_peak = q; hold = j; } }
        }
        float want = hold_peak > LIM_MAX ? LIM_MAX / hold_peak : 1.0f;
        if (want < g_lim_env) g_lim_env = want; else g_lim_env += (want - g_lim_env) * 0.00025f;
        if (g_lim_env > 0.9999f && want == 1.0f) g_lim_env = 1.0f;
        g_lim_sum += (double)g_lim_env - (double)g_lim_g[i]; g_lim_g[i] = g_lim_env;       /* average over the delay = a smooth ramp */
        float g = (float)(g_lim_sum / LIM_N); if (g < g_lim_min) g_lim_min = g;
        a[2 * k] = g_lim_d[2 * i] * g; a[2 * k + 1] = g_lim_d[2 * i + 1] * g;
        g_lim_d[2 * i] = l; g_lim_d[2 * i + 1] = r; g_lim_i = (i + 1) % LIM_N;
    }
}
void rt_audio_mix(int16_t* out, int frames)          /* audio thread */
{
    static float acc[2 * 512];
    uint64_t t0 = rt_now_us();
    for (int done = 0; done < frames;) {
        int n = frames - done; if (n > 512) n = 512;
        memset(acc, 0, sizeof(float) * 2u * (size_t)n);
        lk();                          /* per block, so the game waits a millisecond at most */
        if (g_open && !g_paused) for (int i = 0; i < NS + NT; ++i) if (g_v[i] && g_v[i]->used && g_v[i]->status == ST_PLAYING) mix_voice(g_v[i], acc, n);
        ulk(); if (g_open) mus_mix(acc, n);
        limit(acc, n);
        for (int i = 0; i < 2 * n; ++i) {
            float x = acc[i];
            if (x > 32767.0f) { x = 32767.0f; g_clipped++; } else if (x < -32768.0f) { x = -32768.0f; g_clipped++; }
            out[2 * done + i] = (int16_t)x;
        }
        done += n;
    }
    jobs_run();
    if (g_dump) { fwrite(out, 4, (size_t)frames, g_dump); g_dumped += (uint32_t)frames; }
    g_mixus += rt_now_us() - t0; g_mixframes += (uint64_t)frames;
}
void rt_audio_log(void)                /* now and then: what was played since the last call */
{
    lk(); uint32_t on = 0; for (int i = 0; i < NS + NT; ++i) on += g_v[i] && g_v[i]->used && g_v[i]->status == ST_PLAYING;
    if (g_open) fprintf(stderr, "[sound]  started %u pcm, %u adpcm, %u mp3; %u playing; mixer %.1f%% of a core, peak %u, turned down to %.0f%%, clipped %u, refused %u\n", g_started[0], g_started[1], g_started[2], on,
        g_mixframes ? (double)g_mixus * RATE / ((double)g_mixframes * 10000.0) : 0.0, g_peak, (double)g_lim_min * 100.0, g_clipped, g_bad); g_lim_min = 1.0f;
    if (g_unp_n) fprintf(stderr, "[sound]  unpacked %u sounds (%u ms of audio) on the game's thread: %.1f ms, longest %.1f ms\n", g_unp_n, g_unp_ms, (double)g_unp_us / 1000.0, (double)g_unp_max / 1000.0);
    g_unp_n = g_unp_ms = 0; g_unp_us = g_unp_max = 0;
    g_started[0] = g_started[1] = g_started[2] = g_peak = g_clipped = g_bad = 0; g_mixus = g_mixframes = 0; ulk();
}
static void dump_header(void)
{
    uint32_t h[11] = { 0x46464952u, 36u + g_dumped * 4u, 0x45564157u, 0x20746d66u, 16u, 0x00020001u, RATE, RATE * 4u, 0x00100004u, 0x61746164u, g_dumped * 4u };
    fseek(g_dump, 0, SEEK_SET); fwrite(h, 1, 44, g_dump);
}
static void audio_exit(void) { rt_host_audio_stop(); if (g_dump) { dump_header(); fclose(g_dump); g_dump = NULL; } }

/* ---- Miles functions ---- */
static Voice* vget(uint32_t h) { uint32_t i = h - H_SAMPLE; return i < NS + NT && g_v[i] && g_v[i]->used ? g_v[i] : NULL; }
static uint32_t vnew(int lo, int hi)
{
    for (int i = lo; i < hi; ++i) if (!g_v[i] || !g_v[i]->used) {
        uint8_t* win = NULL;
        if (!g_v[i]) { g_v[i] = (Voice*)calloc(1, sizeof(Voice)); if (!g_v[i]) return 0; } else win = g_v[i]->s.win;
        memset(g_v[i], 0, sizeof(Voice)); g_v[i]->s.win = win; g_v[i]->used = 1; g_v[i]->status = ST_DONE; g_v[i]->pan = 64; g_v[i]->vol = 127; g_v[i]->loops = 1; g_v[i]->lend = 0xffffffffu;
        return H_SAMPLE + (uint32_t)i;
    }
    return 0;
}
static void vstart(Voice* v)
{
    if (!v->s.tag || v->status == ST_PLAYING) return;
    v->status = ST_PLAYING; v->primed = 0; v->snap = 1; g_started[v->s.tag == T_PCM ? 0 : v->s.tag == T_IMA ? 1 : 2]++;
    if (g_log) fprintf(stderr, "[sound] %s %s%d %dch %d Hz (plays at %d) %u ms from %u, vol %d pan %d loops %d\n", v->stream ? "stream" : "sample",
        v->s.tag == T_PCM ? "pcm" : v->s.tag == T_IMA ? "adpcm" : "mp3/", v->s.bits, v->s.ch, v->s.rate, v->rate, (uint32_t)((uint64_t)v->s.frames * 1000u / (uint32_t)v->rate),
        (uint32_t)((uint64_t)(v->fpos + v->skip) * 1000u / (uint32_t)v->rate), v->vol, v->pan, v->loops);
}
static void vseek_ms(Voice* v, uint32_t ms) { if (v->s.tag) { seek_frame(v, (uint32_t)((uint64_t)ms * (uint32_t)v->rate / 1000u)); v->primed = 0; } }
static int clamp127(uint32_t x) { int32_t i = (int32_t)x; return i < 0 ? 0 : i > 127 ? 127 : i; }
#define V(code) do { lk(); Voice* v = vget(IARG(c, 0)); if (v) { code; } ulk(); } while (0)

IMP(waveOutOpen)                       /* (&driver, &waveout, device, format) -> 0 = opened */
{
    static int tried;
    if (!tried) {
        tried = 1; const char* e = getenv("AVP2_NOSOUND"); const char* d = getenv("AVP2_SNDDUMP"); g_log = getenv("AVP2_SNDLOG") != NULL;
        if (!(e && *e && *e != '0')) {
            if (d && *d) { g_dump = fopen(d, "wb"); if (g_dump) dump_header(); }
            g_dev = rt_host_audio_start(); if (g_dev) atexit(audio_exit);
            else fprintf(stderr, "[sound] no audio output device\n");
        }
    }
    if (!g_dev) return 2;
    lk(); g_open = 1; g_paused = 0; ulk();
    ST32(IARG(c, 0), H_DRIVER);
    return 0;
}
IMP(waveOutClose) { UNUSED; lk(); g_open = 0; for (int i = 0; i < NS + NT; ++i) if (g_v[i]) { g_v[i]->used = 0; g_v[i]->status = ST_DONE; } ulk(); return 0; }
IMP(one) { UNUSED; return 1; }
IMP(handle_release) { UNUSED; g_paused = 1; return 1; }
IMP(handle_reacquire) { UNUSED; g_paused = 0; return 1; }
IMP(set_preference) { uint32_t i = IARG(c, 0), o = 0; if (i < 64) { o = g_pref[i]; g_pref[i] = IARG(c, 1); } return o; }
IMP(get_preference) { uint32_t i = IARG(c, 0); return i < 64 ? g_pref[i] : 0; }
IMP(set_master) { lk(); g_master = clamp127(IARG(c, 1)); ulk(); return 0; }
IMP(get_master) { UNUSED; return (uint32_t)g_master; }

IMP(allocate_sample) { UNUSED; lk(); uint32_t h = g_open ? vnew(0, NS) : 0; ulk(); return h; }
IMP(release) { V(v->used = 0; v->status = ST_DONE); return 0; }
IMP(init_sample)
{
    V( v->status = ST_DONE; v->vol = 127; v->pan = 64; v->rate = 11025; v->loops = 1; v->lstart = 0; v->lend = 0xffffffffu; v->type = 0; v->s.tag = 0 );
    return 0;
}
IMP(set_sample_type) { V(v->type = (int)IARG(c, 1)); return 0; }
IMP(set_sample_address)                /* raw PCM in the format given by set_sample_type */
{
    V( Src* s = &v->s; memset(s, 0, sizeof *s); s->tag = T_PCM; s->bits = v->type & 1 ? 16 : 8; s->ch = v->type & 2 ? 2 : 1; s->rate = v->rate; s->mem = g_mem + IARG(c, 1); s->len = IARG(c, 2);
       if (!src_ok(s)) { s->tag = 0; g_bad++; } seek_frame(v, 0); v->primed = 0 );
    return 0;
}
IMP(set_sample_file)                   /* a whole WAV file in memory */
{
    uint32_t ok = 0;
    V( ok = (uint32_t)wav_open(&v->s, g_mem + IARG(c, 1), NULL, 0); if (ok) { v->rate = v->s.rate; seek_frame(v, 0); v->primed = 0; } else { v->s.tag = 0; g_bad++; } );
    return ok;
}
IMP(set_rate) { V( int r = (int)IARG(c, 1); if (r < 100) r = 100; if (r > 400000) r = 400000; v->rate = r ); return 0; }
IMP(set_volume) { V(v->vol = clamp127(IARG(c, 1))); return 0; }
IMP(set_pan) { V(v->pan = clamp127(IARG(c, 1))); return 0; }
IMP(get_volume) { uint32_t r = 0; V(r = (uint32_t)v->vol); return r; }
IMP(get_pan) { uint32_t r = 0; V(r = (uint32_t)v->pan); return r; }
IMP(set_loop_block) { V(v->lstart = IARG(c, 1); v->lend = IARG(c, 2)); return 0; }
IMP(set_loop_count) { V(v->loops = (int)IARG(c, 1); if (v->loops < 0) v->loops = 1); return 0; }
IMP(set_ms) { V(vseek_ms(v, IARG(c, 1))); return 0; }
IMP(resume) { V(vstart(v)); return 0; }
IMP(stop) { V(if (v->status == ST_PLAYING) v->status = ST_STOPPED); return 0; }
IMP(set_user) { V(if (IARG(c, 1) < 8) v->user[IARG(c, 1)] = IARG(c, 2)); return 0; }
IMP(get_user) { uint32_t r = 0; V(if (IARG(c, 1) < 8) r = v->user[IARG(c, 1)]); return r; }

IMP(open_stream)                       /* (driver, "\\\\<guest file handle>", memory): the WAV at that handle's position */
{
    const char* n = (const char*)g_mem + IARG(c, 1); char path[600]; uint32_t pos, h = 0; while (*n == '\\') ++n;
    if (!rt_file_where((uint32_t)strtoul(n, NULL, 10), path, sizeof path, &pos)) { g_bad++; return 0; }
    lk();
    FILE* f = file_for(path);
    if (f && g_open && (h = vnew(NS, NS + NT)) != 0) {
        Voice* v = vget(h); uint8_t* win = v->s.win; uint32_t av;
        int ok = wav_open(&v->s, NULL, f, pos); v->s.win = win ? win : (uint8_t*)malloc(WIN); v->stream = 1;
        if (!ok || !v->s.win) { v->used = 0; h = 0; }
        else { v->rate = v->s.rate; seek_frame(v, 0); src_at(&v->s, 0, v->s.len < WIN ? v->s.len : WIN, &av); }
    }
    if (!h) g_bad++;
    ulk(); return h;
}
IMP(start_stream) { V(if (v->s.tag) { v->status = ST_STOPPED; seek_frame(v, 0); vstart(v); }); return 0; }
IMP(pause_stream) { V(if (IARG(c, 1)) { if (v->status == ST_PLAYING) v->status = ST_STOPPED; } else vstart(v)); return 0; }

/* whole-file decompression: returns a WAV file image in guest memory (freed by the game with AIL_mem_free_lock) */
static uint32_t decompress(Src* s, uint32_t pout, uint32_t psize)
{
    uint64_t t0 = rt_now_us(); Voice* v = (Voice*)calloc(1, sizeof *v); if (!v) return 0;
    v->s = *s; v->loops = 1; if (!src_ok(&v->s)) { free(v); g_bad++; return 0; }
    seek_frame(v, 0);
    size_t cap = (size_t)v->s.frames * (size_t)v->s.ch * 2u + 16384u, n = 0; int ch = v->s.ch; uint32_t rate = (uint32_t)v->s.rate;
    uint8_t* b = (uint8_t*)malloc(cap);
    while (b && decode(v)) {
        size_t k = (size_t)v->n * (size_t)v->pch * 2u; ch = v->pch;
        if (n + k > cap) { cap = cap * 2 + k; uint8_t* nb = (uint8_t*)realloc(b, cap); if (!nb) { free(b); b = NULL; break; } b = nb; }
        memcpy(b + n, v->pcm, k); n += k;
    }
    if (s->tag == T_MP3 && v->mp3.header[0]) { static const int hz[3] = { 44100, 48000, 32000 }; int k = v->mp3.header[2] >> 2 & 3; if (k < 3) rate = (uint32_t)(hz[k] >> (v->mp3.header[1] & 8 ? 0 : v->mp3.header[1] & 16 ? 1 : 2)); }
    if (s->tag == T_IMA && n > (size_t)v->s.frames * (size_t)ch * 2u) n = (size_t)v->s.frames * (size_t)ch * 2u;
    uint32_t g = b && n ? rt_malloc((uint32_t)n + 44u) : 0;
    if (g) {
        uint32_t h[11] = { 0x46464952u, 36u + (uint32_t)n, 0x45564157u, 0x20746d66u, 16u, 1u | (uint32_t)ch << 16, rate, rate * 2u * (uint32_t)ch, 2u * (uint32_t)ch | 16u << 16, 0x61746164u, (uint32_t)n };
        memcpy(g_mem + g, h, 44); memcpy(g_mem + g + 44, b, n);
        ST32(pout, g); if (psize) ST32(psize, (uint32_t)n + 44u);
    }
    free(b); free(v);
    t0 = rt_now_us() - t0; g_unp_n++; g_unp_us += t0; if (t0 > g_unp_max) g_unp_max = t0; g_unp_ms += (uint32_t)((uint64_t)n * 500u / (rate * (uint32_t)ch));
    return g != 0;
}
IMP(decompress_ADPCM)                  /* (AILSOUNDINFO {format, data, length, rate, bits, channels, samples, block, initial}, &wav, &size) */
{
    uint32_t i = IARG(c, 0); Src s; memset(&s, 0, sizeof s);
    s.tag = (int)LD32(i); s.mem = g_mem + LD32(i + 4); s.len = LD32(i + 8); s.rate = (int)LD32(i + 12); s.bits = (int)LD32(i + 16); s.ch = (int)LD32(i + 20); s.frames = LD32(i + 24); s.block = LD32(i + 28);
    return decompress(&s, IARG(c, 1), IARG(c, 2));
}
IMP(mem_free_lock) { uint32_t g = IARG(c, 0); job_cancel(g); rt_free(g); return 0; }
IMP(decompress_ASI)                    /* (data, length, ".mp3", &wav, &size, callback) */
{
    Src s; memset(&s, 0, sizeof s); mp3dec_frame_info_t fi; mp3dec_t* d = (mp3dec_t*)malloc(sizeof *d); uint32_t len = IARG(c, 1);
    if (!d) return 0;
    mp3dec_init(d); memset(&fi, 0, sizeof fi); mp3dec_decode_frame(d, g_mem + IARG(c, 0), (int)len, NULL, &fi); free(d);       /* only the header: channels, rate, bit rate */
    if (!fi.frame_bytes || !fi.hz || !fi.bitrate_kbps) { g_bad++; return 0; }
    uint64_t t0 = rt_now_us(); uint32_t ch = (uint32_t)fi.channels, rate = (uint32_t)fi.hz, n = 0, pout = IARG(c, 3), psize = IARG(c, 4);
    Job* j = (Job*)calloc(1, sizeof *j); if (!j) return 0;
    j->len = len; j->src = (uint8_t*)malloc(len); if (!j->src) { free(j); return 0; }
    memcpy(j->src, g_mem + IARG(c, 0), len);          /* the game may free the compressed file at once */
    mp3dec_init(&j->d);
    for (uint32_t o = 0; o < len;) { int k = mp3dec_decode_frame(&j->d, j->src + o, (int)(len - o), NULL, &fi); if (!fi.frame_bytes) break; o += (uint32_t)fi.frame_bytes; if (k) n += (uint32_t)(k * fi.channels) * 2u; }   /* headers only: the unpacked size */
    mp3dec_init(&j->d);
    uint32_t g = n ? rt_malloc(n + 44u) : 0;
    if (!g) { job_free(j); g_bad++; return 0; }
    uint32_t h[11] = { 0x46464952u, 36u + n, 0x45564157u, 0x20746d66u, 16u, 1u | ch << 16, rate, rate * 2u * ch, 2u * ch | 16u << 16, 0x61746164u, n };
    memcpy(g_mem + g, h, 44); memset(g_mem + g + 44, 0, n);
    j->g = g; j->at = g + 44u; j->end = j->at + n;
    if (job_step(j, 12)) job_free(j);                  /* 0.3 s now, the rest by the audio thread */
    else { int i = 0; lk(); while (i < NJ && g_job[i]) ++i; if (i < NJ) g_job[i] = j; ulk(); if (i == NJ) { while (!job_step(j, 1000)) {} job_free(j); } }
    ST32(pout, g); if (psize) ST32(psize, n + 44u);
    t0 = rt_now_us() - t0; g_unp_n++; g_unp_us += t0; if (t0 > g_unp_max) g_unp_max = t0; g_unp_ms += (uint32_t)((uint64_t)n * 500u / (rate * ch));
    return 1;
}

#define A(name, pop, fn) { "mss32.dll", "_AIL_" name "@" #pop, imp_##fn, pop }
const RtImpImpl rt_impls_audio[] = {
    A("waveOutOpen", 16, waveOutOpen), A("waveOutClose", 4, waveOutClose), A("startup", 0, one),
    A("digital_handle_release", 4, handle_release), A("digital_handle_reacquire", 4, handle_reacquire),
    A("set_preference", 8, set_preference), A("get_preference", 4, get_preference),
    A("set_digital_master_volume", 8, set_master), A("digital_master_volume", 4, get_master),
    A("allocate_sample_handle", 4, allocate_sample), A("release_sample_handle", 4, release), A("init_sample", 4, init_sample),
    A("set_sample_type", 12, set_sample_type), A("set_sample_address", 12, set_sample_address), A("set_sample_file", 12, set_sample_file),
    A("set_sample_playback_rate", 8, set_rate), A("set_sample_volume", 8, set_volume), A("set_sample_pan", 8, set_pan),
    A("sample_volume", 4, get_volume), A("sample_pan", 4, get_pan), A("set_sample_loop_block", 12, set_loop_block),
    A("set_sample_loop_count", 8, set_loop_count), A("set_sample_ms_position", 8, set_ms), A("resume_sample", 4, resume), A("stop_sample", 4, stop),
    A("set_sample_user_data", 12, set_user), A("sample_user_data", 8, get_user),
    A("open_stream", 12, open_stream), A("close_stream", 4, release), A("start_stream", 4, start_stream), A("pause_stream", 8, pause_stream),
    A("set_stream_playback_rate", 8, set_rate), A("set_stream_volume", 8, set_volume), A("set_stream_pan", 8, set_pan),
    A("stream_volume", 4, get_volume), A("stream_pan", 4, get_pan), A("set_stream_loop_count", 8, set_loop_count),
    A("set_stream_ms_position", 8, set_ms), A("set_stream_user_data", 12, set_user),
    A("mem_free_lock", 4, mem_free_lock), A("decompress_ADPCM", 12, decompress_ADPCM), A("decompress_ASI", 24, decompress_ASI),
};
const uint32_t rt_nimpls_audio = sizeof rt_impls_audio / sizeof rt_impls_audio[0];
