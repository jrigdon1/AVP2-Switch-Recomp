// Text for the guest's Windows font calls (rt_font.c).
#ifndef AVP2_RT_FONT_H
#define AVP2_RT_FONT_H
#include <stdint.h>
typedef struct RtFont RtFont;
RtFont* rt_font_new(int height, int width, int bold, int italic, int underline);   /* as CreateFontA for Arial */
void rt_font_free(RtFont* f);
int  rt_font_height(const RtFont* f);
int  rt_font_draw(RtFont* f, const uint8_t* s, int n, int extra, int x, int y, void (*set)(void*, int, int), void* u);
#endif
