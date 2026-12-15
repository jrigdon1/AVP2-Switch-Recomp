// Music engine behind the fake DirectMusic (rt_dmusic.c): files, sequencer and DLS synth. No guest types in here.
#ifndef AVP2_RT_MUSIC_H
#define AVP2_RT_MUSIC_H
#include <stdint.h>
enum { MK_NONE, MK_DLS, MK_STYLE, MK_SEG, MK_BAND };
typedef struct MObj { int kind; int refs; uint8_t guid[16]; int has_guid; uint16_t name[64]; } MObj;   /* first member of every object */
typedef struct { int option; void* user; } MNotify;             /* option = DMUS_NOTIFICATION_SEG*, user = what mus_play was given */
/* a file refers to another one (instrument bank, style): returns the loaded object with a reference for the caller, or NULL */
typedef struct { uint8_t cls[16], guid[16]; uint32_t valid; uint16_t name[64], file[260]; } MRef;
typedef MObj* (*MResolve)(void* ctx, const MRef* ref, int kind);

MObj* mus_parse(int kind, const uint8_t* data, uint32_t n, MResolve res, void* ctx);   /* NULL = not a file of that kind */
void  mus_ref(MObj* o);  void mus_unref(MObj* o);
MObj* mus_style_band(MObj* style, const uint16_t* name);       /* NULL name = the default band; new reference */
MObj* mus_style_motif(MObj* style, const uint16_t* name);      /* a segment that plays the motif */
MObj* mus_band_segment(MObj* band);
uint32_t mus_seg_length(MObj* seg);  uint32_t mus_seg_repeats(MObj* seg);  void mus_seg_set_repeats(MObj* seg, uint32_t n);
const char* mus_name(MObj* o);                                   /* for logs: static buffer */

int   mus_play(MObj* seg, uint32_t flags, void* user, uint32_t* start);   /* DMUS_SEGF_*; `user` comes back in the notifications; 1 = queued */
void  mus_stop(MObj* seg, void* user, uint32_t flags);          /* both NULL = everything */
int   mus_playing(MObj* seg, void* user);
int   mus_notify(MNotify* n);                                    /* next notification, 0 = none */
void  mus_set_volume(int centibel);  void mus_set_voices(int n);
void  mus_set_reverb(int on, float in_db, float mix_db, float ms, float hf);
uint32_t mus_clock(void);                                        /* music time now (768 per quarter note) */
void  mus_mix(float* acc, int frames);                           /* audio thread: adds RT_AUDIO_RATE stereo, +-32768 */
void  mus_log(void);
#endif
