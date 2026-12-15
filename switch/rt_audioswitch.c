// Sound output on Switch: audout (48 kHz 16-bit stereo), fed by a thread on core 1 (the game's thread is on core 0).
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt_host.h"
#define NB 3
#define FR 1024                        /* 21 ms; exactly one 4 KB page, as audout wants */
static Thread g_th; static volatile int g_stop; static int g_on; static AudioOutBuffer g_b[NB];
static void audio_thread(void* a)
{
    (void)a;
    for (int i = 0; i < NB; ++i) { rt_audio_mix((int16_t*)g_b[i].buffer, FR); armDCacheFlush(g_b[i].buffer, FR * 4); audoutAppendAudioOutBuffer(&g_b[i]); }
    while (!g_stop) {
        AudioOutBuffer* r = NULL; u32 n = 0;
        if (R_FAILED(audoutWaitPlayFinish(&r, &n, 200000000ull)) || !n || !r) continue;       /* e.g. the console slept: wait again */
        while (r) {                                          /* every buffer that finished */
            rt_audio_mix((int16_t*)r->buffer, FR); armDCacheFlush(r->buffer, FR * 4); audoutAppendAudioOutBuffer(r);
            r = NULL; n = 0; if (R_FAILED(audoutGetReleasedAudioOutBuffer(&r, &n)) || !n) break;
        }
    }
}
int rt_host_audio_start(void)
{
    Result rc = audoutInitialize();
    if (R_FAILED(rc)) { fprintf(stderr, "[sound] audoutInitialize failed: 0x%x\n", rc); return 0; }
    for (int i = 0; i < NB; ++i) {
        void* p = aligned_alloc(0x1000, FR * 4); if (!p) { audoutExit(); return 0; }
        memset(p, 0, FR * 4); g_b[i].next = NULL; g_b[i].buffer = p; g_b[i].buffer_size = FR * 4; g_b[i].data_size = FR * 4; g_b[i].data_offset = 0;
    }
    rc = audoutStartAudioOut();
    /* above the game's priority (0x2C): it must never run dry; the mix takes a few percent of the core */
    if (R_SUCCEEDED(rc)) rc = threadCreate(&g_th, audio_thread, NULL, NULL, 0x20000, 0x20, 1);
    if (R_SUCCEEDED(rc)) rc = threadStart(&g_th);
    if (R_FAILED(rc)) { fprintf(stderr, "[sound] audio output failed: 0x%x\n", rc); audoutExit(); return 0; }
    g_on = 1; fprintf(stderr, "[sound] audio output started: %u Hz, %u channels\n", audoutGetSampleRate(), audoutGetChannelCount());
    return 1;
}
void rt_host_audio_stop(void)
{
    if (!g_on) return;
    g_on = 0; g_stop = 1; threadWaitForExit(&g_th); threadClose(&g_th); audoutStopAudioOut(); audoutExit();
}
