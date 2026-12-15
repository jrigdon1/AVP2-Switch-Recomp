// Platform layer interface: a window that shows the guest screen, and input fed into the runtime.
// rt_hostwin.c implements the platform side on Windows (Win32 window + raw input); other platforms (Switch: libnx
// HID + deko3d) implement the same three functions. The rt_input_* functions are the runtime side.
#ifndef AVP2_RT_HOST_H
#define AVP2_RT_HOST_H
#include <stdint.h>
#include <stddef.h>

/* platform side */
int  rt_host_window_open(uint32_t w, uint32_t h);                 /* 1 = a window is shown (0: headless) */
void rt_host_present(const uint32_t* argb, uint32_t w, uint32_t h, uint32_t pitch_px);
void rt_host_pump(void);                                            /* read pending platform events into rt_input_* */
const uint8_t* rt_host_font(int bold, size_t* size, int* is_bold);   /* a TrueType file for text (rt_font.c), NULL = none; is_bold: the file itself is a bold face */
int  rt_host_cursor_create(const uint8_t* res, uint32_t size);   /* RT_CURSOR resource (hotspot + DIB) -> id > 0, 0 = none */
#define RT_AUDIO_RATE 48000
int  rt_host_audio_start(void);                                  /* start a thread that plays what rt_audio_mix makes (16-bit stereo, RT_AUDIO_RATE); 0 = no device */
void rt_host_audio_stop(void);
void rt_host_cursor_set(int id, int visible);                       /* id 0 = system arrow, -1 = no cursor */

/* runtime side */
void rt_audio_mix(int16_t* out, int frames);                       /* rt_audio.c: the next frames of the mix (audio thread) */
void rt_input_key(uint32_t dik, int down);                          /* DirectInput keyboard: DIK scan code */
void rt_input_mouse(int dx, int dy, int dz);                        /* DirectInput mouse: relative motion, wheel (120/notch) */
void rt_input_button(int button, int down);                         /* DirectInput mouse buttons 0..3 */
void rt_input_vk(uint32_t vk, int down);                            /* GetAsyncKeyState / GetKeyboardState */
void rt_input_post_msg(uint32_t msg, uint32_t wparam, uint32_t lparam);   /* Win32 message to the guest main window */
void rt_input_script_tick(uint32_t frame);                         /* AVP2_KEYS scripted presses, once per frame */
/* on-screen keyboard for the game's text fields (rt_win.c): the field being edited was drawn; step once per frame; the platform's keyboard */
void rt_text_seen(uint32_t edit, uint32_t text, uint32_t cursor, uint32_t size);
extern volatile int rt_text_busy, rt_text_held;                       /* busy: the platform sends no input of its own; held: it has a button down */
int rt_host_text(const char* title, const char* now, char* out, int max);                /* 1 = entered, 0 = cancelled, -1 = there is none */
void rt_input_keypress(uint32_t vk, uint32_t scan, int down);      /* a whole key press: DirectInput + key state + messages */
#endif
