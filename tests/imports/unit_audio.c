// Checks the decoders and the mixer of runtime/rt_audio.c on every WAV inside the given .REZ archives (the user's own copy).
// Build: gcc -std=gnu11 -O2 -w -Iruntime -o .tmp/unit_audio.exe tests/imports/unit_audio.c -lm
// Run:   .tmp/unit_audio.exe C:/path/to/game/SOUNDS.REZ ...
#include "../../runtime/rt_audio.c"
#include <math.h>
uint8_t* g_mem; static uint32_t g_top = 64;
uint32_t rt_malloc(uint32_t n) { uint32_t a = g_top; (void)n; return a; } void rt_free(uint32_t a) { (void)a; }
uint64_t rt_now_us(void) { return 0; }
int rt_file_where(uint32_t h, char* p, size_t n, uint32_t* pos) { return 0; }
int rt_host_audio_start(void) { return 1; } void rt_host_audio_stop(void) {}
int main(int argc, char** argv)
{
    int bad = 0; g_mem = malloc(64u << 20);
    for (int a = 1; a < argc; ++a) {
        FILE* f = fopen(argv[a], "rb"); if (!f) continue; fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f); uint8_t* d = malloc(sz); fread(d, 1, sz, f);
        uint32_t cnt[3] = {0}, fail = 0, shortd = 0, differ = 0, seekbad = 0; double seam = 0, inner = 0, jit[3] = {0}; uint64_t ns = 0, ni = 0;
        for (long p = 0; p + 12 < sz; ++p) {
            if (memcmp(d + p, "RIFF", 4) || memcmp(d + p + 8, "WAVE", 4) || p + (long)rd32(d + p + 4) > sz) continue;
            static Voice v; Src s; if (!wav_open(&s, d + p, NULL, 0)) { fail++; printf("  refused at %ld: tag %x ch %d bits %d rate %d len %u\n", p, s.tag, s.ch, s.bits, s.rate, s.len); continue; }
            int t = s.tag == T_PCM ? 0 : s.tag == T_IMA ? 1 : 2; cnt[t]++;
            /* decode everything from memory; the same from the file must give the same samples */
            memset(&v, 0, sizeof v); v.s = s; v.loops = 1; v.lend = ~0u; seek_frame(&v, 0); int l, r, pl = 0; uint32_t n = 0; uint64_t hs = 0; double dsum = 0, esum = 0;
            while (next_frame(&v, &l, &r)) { if (n) { double q = abs(l - pl); dsum += q; esum += abs(l); if (t == 1) { if (v.i == 1) { seam += q; ns++; } else { inner += q; ni++; } } } pl = l; ++n; hs = hs * 31 + (uint16_t)l + ((uint64_t)(uint16_t)r << 16); }
            if (esum > 0) jit[t] += dsum / esum;
            if (fabs((double)n - s.frames) > (t == 2 ? 6000 + s.frames * 0.02 : 4000)) { shortd++; if (shortd < 5) printf("  length: got %u frames, header says %u (tag %x, %u bytes)\n", n, s.frames, s.tag, s.len); }
            static Voice w; uint8_t* win = w.s.win; memset(&w, 0, sizeof w); if (!wav_open(&w.s, NULL, f, (uint32_t)p)) { differ++; continue; } w.s.win = win ? win : malloc(WIN); w.loops = 1; w.lend = ~0u; seek_frame(&w, 0);
            uint64_t h2 = 0; while (next_frame(&w, &l, &r)) h2 = h2 * 31 + (uint16_t)l + ((uint64_t)(uint16_t)r << 16); differ += h2 != hs;
            if (t < 2 && s.frames > 5000) { seek_frame(&v, 3333); next_frame(&v, &l, &r); seek_frame(&w, 0); int l2; for (int i = 0; i < 3334; ++i) next_frame(&w, &l2, &r); seekbad += l != l2; }
            p += 11;
        }
        printf("%s: %u pcm, %u adpcm, %u mp3; refused %u, wrong length %u, file != memory %u, bad seek %u; adpcm step at block seams %.1f vs inside %.1f; roughness pcm %.3f adpcm %.3f mp3 %.3f\n", argv[a], cnt[0], cnt[1], cnt[2], fail, shortd, differ, seekbad,
            ns ? seam / ns : 0, ni ? inner / ni : 0, cnt[0] ? jit[0] / cnt[0] : 0, cnt[1] ? jit[1] / cnt[1] : 0, cnt[2] ? jit[2] / cnt[2] : 0);
        bad += shortd + differ + seekbad; free(d); fclose(f);
    }
    /* unpacking speech: the start on this thread, the rest by jobs_run, must equal decoding it all at once */
    for (int a = 1; a < argc; ++a) {
        FILE* f = fopen(argv[a], "rb"); if (!f) continue; fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f); uint8_t* d = malloc(sz); fread(d, 1, sz, f); fclose(f); uint32_t n = 0, wrong = 0, early = 0; static CPU c;
        for (long p = 0; p + 12 < sz; ++p) {
            Src s; if (memcmp(d + p, "RIFF", 4) || memcmp(d + p + 8, "WAVE", 4) || p + (long)rd32(d + p + 4) > sz || !wav_open(&s, d + p, NULL, 0) || s.tag != T_MP3) continue;
            uint32_t in = 40u << 20, arg[6] = { in, s.len, 0, 4, 8, 0 }; memcpy(g_mem + in, s.mem, s.len); c.r[4] = 32u << 20; g_top = 4096; for (int i = 0; i < 6; ++i) ST32(c.r[4] + 4 + 4 * i, arg[i]);
            if (!imp_decompress_ASI(&c)) { wrong++; continue; } memset(g_mem + in, 0xee, s.len);
            if (n % 10 == 3) { ST32(c.r[4] + 4, LD32(4)); imp_mem_free_lock(&c); for (int i = 0; i < NJ; ++i) early += g_job[i] != NULL; n++; continue; }
            for (int k = 0; k < 100000 && g_job[0]; ++k) jobs_run();
            static Voice v; memset(&v, 0, sizeof v); v.s = s; seek_frame(&v, 0); uint32_t at = LD32(4) + 44u, left = LD32(8) - 44u; int ok = 1;
            while (decode(&v)) { uint32_t k = (uint32_t)(v.n * v.pch) * 2u; if (k > left || memcmp(g_mem + at, v.pcm, k)) { ok = 0; break; } at += k; left -= k; }
            wrong += !ok || left > 2u * 4608u; n++;
        }
        if (n) printf("%s: %u mp3 unpacked in pieces, %u wrong, %u left after free\n", argv[a], n, wrong, early); bad += wrong + early; free(d);
    }
    printf(bad ? "PROBLEMS: %d\n" : "ALL OK\n", bad); return bad != 0;
}
