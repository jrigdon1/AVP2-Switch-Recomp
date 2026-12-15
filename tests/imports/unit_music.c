// Plays every segment of the game's music (folders extracted from AVP2.REZ, the user's own copy) through runtime/rt_music.c.
// Build: gcc -std=gnu11 -O2 -w -Iruntime -o .tmp/unit_music.exe tests/imports/unit_music.c -lm
// Run:   unit_music <Music folder>/<theme> ...            every .SGT: parse, play, statistics; ends with ALL OK
//        -root N  another chord root      -wav out.wav -seg A.SGT[,B.SGT...]  record these, each queued when the last one is about to end
#include "../../runtime/rt_music.c"
#include <dirent.h>
#include <strings.h>
static char g_dir[512]; static struct { uint8_t g[16]; MObj* o; } g_c[512]; static int g_nc, g_missing, g_loads;
static MObj* load(const char* name, int kind, const uint8_t* ref);
static MObj* resolve(void* ctx, const MRef* r, int kind)
{
    for (int i = 0; i < g_nc; ++i) if (!memcmp(g_c[i].g, r->guid, 16)) { mus_ref(g_c[i].o); return g_c[i].o; }
    char f[260]; int k = 0; for (; k < 259 && r->file[k]; ++k) f[k] = (char)r->file[k]; f[k] = 0;
    MObj* o = load(f, kind, r->guid); if (!o) { g_missing++; printf("  missing: '%s'\n", f); } return o;
}
static MObj* load(const char* name, int kind, const uint8_t* ref)
{
    char p[1024], *real = NULL; DIR* d = opendir(g_dir); struct dirent* e; while (d && (e = readdir(d))) if (!strcasecmp(e->d_name, name)) real = strdup(e->d_name); if (d) closedir(d);
    if (!real) return NULL; snprintf(p, sizeof p, "%s/%s", g_dir, real); FILE* f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f); uint8_t* b = malloc(n); fread(b, 1, n, f); fclose(f); g_loads++;
    MObj* o = mus_parse(kind, b, (uint32_t)n, resolve, NULL); memset(b, 0xdd, n); free(b);
    if (o && ref) { memcpy(g_c[g_nc].g, ref, 16); g_c[g_nc++].o = o; mus_ref(o); }
    return o;
}
static void wavhead(FILE* f, uint32_t n) { uint32_t h[11] = { 0x46464952, 36 + n * 4, 0x45564157, 0x20746d66, 16, 2 << 16 | 1, RATE, RATE * 4, 16 << 16 | 4, 0x61746164, n * 4 }; rewind(f); fwrite(h, 4, 11, f); }
int main(int argc, char** argv)
{
    const char* wav = NULL; char* seg = NULL; setvbuf(stdout, NULL, _IONBF, 0); int bad = 0; double tsec = 0; uint32_t t_n = 0, t_ni = 0, t_nk = 0, t_np = 0, t_st = 0, pv = 0; float pk = 0; static float acc[2 * 480]; mus_set_reverb(1, 0, -10, 3200, 0.001f);
    for (int a = 1; a < argc; ++a) {
        if (!strcmp(argv[a], "-root")) { g_root = atoi(argv[++a]); continue; } if (!strcmp(argv[a], "-wav")) { wav = argv[++a]; continue; } if (!strcmp(argv[a], "-seg")) { seg = argv[++a]; continue; }
        snprintf(g_dir, sizeof g_dir, "%s", argv[a]);
        if (wav) {
            FILE* f = fopen(wav, "wb"); uint32_t fr = 0; wavhead(f, 0); g_log = 1; static int16_t out[960]; char* q = strtok(seg, ","); int tail = 0; MNotify no; MObj* o = NULL;
            while (q || tail < 400) {
                if (q && !primary()) { o = load(q, MK_SEG, NULL); mus_play(o, 0, o, NULL); q = strtok(NULL, ","); }
                memset(acc, 0, sizeof acc); mus_mix(acc, 480); for (int i = 0; i < 960; ++i) { float x = acc[i]; out[i] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x); } fwrite(out, 4, 480, f); fr += 480; if (fr % (RATE * 10) == 0) mus_log();
                while (mus_notify(&no)) { printf("notify %d at %.0f\n", no.option, g_now); if (no.option == 2 && q) { o = load(q, MK_SEG, NULL); mus_play(o, 0x2000, o, NULL); q = strtok(NULL, ","); } }
                if (!primary()) ++tail;
            }
            wavhead(f, fr); fclose(f); return 0;
        }
        DIR* d = opendir(g_dir); struct dirent* e; double sec = 0; int n = 0; uint32_t tn = 0, ni = 0, nk = 0, np = 0, unk = 0, st = 0; g_missing = 0; g_loads = 0;
        while (d && (e = readdir(d))) {
            size_t l = strlen(e->d_name); if (l < 4 || strcasecmp(e->d_name + l - 4, ".SGT")) continue; ++n;
            MObj* o = load(e->d_name, MK_SEG, NULL); if (!o) { ++bad; printf("  refused: %s\n", e->d_name); continue; } Seg* s = (Seg*)o; unk += s->unknown;
            st_notes = st_played = st_noinst = st_nokey = st_stolen = st_nopat = st_peakv = 0; st_peak = 0;
            mus_play(o, 0, o, NULL); int ended = 0, fr = 0, lim = RATE * 900; while (ended != 1 && fr < lim) { memset(acc, 0, sizeof acc); mus_mix(acc, 480); fr += 480; MNotify no; while (mus_notify(&no)) if (no.option == 1) ended = 1; for (int i = 0; i < 960; ++i) if (!(acc[i] > -1e6f && acc[i] < 1e6f)) { ++bad; printf("  %s: bad sample\n", e->d_name); break; } }
            if (!ended) { ++bad; printf("  %s never ended\n", e->d_name); mus_stop(NULL, NULL, 0); mus_mix(acc, 480); }
            if (st_noinst || st_nokey || st_nopat || st_stolen || !st_played) printf("  %-18s %5.1f s %4u notes, %u without instrument, %u no key, %u no pattern, %u stolen, %u voices, peak %.0f\n", e->d_name, (double)fr / RATE, st_notes, st_noinst, st_nokey, st_nopat, st_stolen, st_peakv, st_peak);
            sec += (double)fr / RATE; tn += st_notes; ni += st_noinst; nk += st_nokey; np += st_nopat; st += st_stolen; if (st_peakv > pv) pv = st_peakv; if (st_peak > pk) pk = st_peak;
            for (int i = 0; i < 100; ++i) mus_mix(acc, 480); mus_unref(o);
        }
        if (d) closedir(d); for (int i = 0; i < NPC; ++i) { g_ch[i].in = NULL; if (g_ch[i].dls) unref(&g_ch[i].dls->o); g_ch[i].dls = NULL; } for (int i = 0; i < MAXV; ++i) vox_free(&g_vx[i]);
        for (int i = 0; i < g_nc; ++i) if (g_c[i].o->kind == MK_STYLE) { mus_unref(g_c[i].o); g_c[i].o = NULL; } for (int i = 0; i < g_nc; ++i) if (g_c[i].o) { if (g_c[i].o->refs != 1) { ++bad; printf("  %s: %d references left\n", mus_name(g_c[i].o), g_c[i].o->refs); } mus_unref(g_c[i].o); } g_nc = 0;
        printf("%s: %d segments, %.0f s, %d files loaded, %d missing, %u unknown tracks/events; %u notes, %u without instrument, %u outside keys, %u no pattern, %u stolen\n", argv[a], n, sec, g_loads, g_missing, unk, tn, ni, nk, np, st); tsec += sec; t_n += tn; t_ni += ni; t_nk += nk; t_np += np; t_st += st;
    }
    printf("root %d: %.0f s of music, %u notes, %u without instrument, %u outside keys, %u no pattern, %u stolen, most voices %u, peak %.0f\n%s\n", g_root, tsec, t_n, t_ni, t_nk, t_np, t_st, pv, pk, bad ? "FAILED" : "ALL OK"); return bad != 0;
}
