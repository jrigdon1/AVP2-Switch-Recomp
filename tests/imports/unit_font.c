// Text drawer against Windows GDI: one BMP with pairs of lines (ours above, GDI's below) for the fonts the engine creates.
// gcc -std=gnu11 -O1 -w -Iruntime -o .tmp/unit_font.exe tests/imports/unit_font.c runtime/rt*.c -lm -lgdi32 -luser32 -lwinmm ; unit_font out.bmp
#include <windows.h>
#include "rt.h"
#include "rt_font.h"
#include <stdio.h>
const RtFunc rt_funcs[] = { { 0, 0 } }; const uint32_t rt_nfuncs = 0; const RtFuncName rt_func_names[] = { { 0, "x" } }; const uint32_t rt_nfunc_names = 0;
const RtImport rt_imports[] = { { 0, "x", "x" } }; const uint32_t rt_nimports = 0;
#define W 760
#define H 560
static uint32_t* px;
static void set(void* u, int x, int y) { if (x >= 0 && y >= 0 && x < W && y < H) px[y * W + x] = *(uint32_t*)u; }
int main(int n, char** a)
{
    static const struct { int h, w, b; } k[] = { { 14, 6, 0 }, { 12, 5, 0 }, { 12, 6, 0 }, { 14, 10, 0 }, { 12, 7, 1 }, { 15, 8, 1 }, { 18, 10, 1 }, { 22, 13, 1 }, { 29, 16, 1 } };
    const char* s = "Unwelcome Guests 12.10.26 19:26:36 Normal - Quick load (F9): gjpqy &@#%? \xe9\xfc";
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), W, -H, 1, 32 } }; HDC dc = CreateCompatibleDC(NULL); HBITMAP bm = CreateDIBSection(dc, &bi, 0, (void**)&px, NULL, 0); SelectObject(dc, bm);
    SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(120, 255, 120)); int y = 4;
    for (int i = 0; i < 9; ++i) {
        RtFont* f = rt_font_new(k[i].h, k[i].w, k[i].b, 0, 0); uint32_t c = 0xFFFFFF; int w = rt_font_draw(f, s, strlen(s), 0, 4, y, set, &c);
        HFONT g = CreateFontA(k[i].h, k[i].w, 0, 0, k[i].b ? 700 : 400, 0, 0, 0, 1, 0, 0, NONANTIALIASED_QUALITY, 0, "Arial"); SelectObject(dc, g); SIZE z; GetTextExtentPoint32A(dc, s, strlen(s), &z); TextOutA(dc, 4, y + k[i].h + 2, s, strlen(s)); GdiFlush();
        printf("h %d w %d: ours %d x %d, gdi %d x %d\n", k[i].h, k[i].w, w, rt_font_height(f), z.cx, z.cy); y += 2 * k[i].h + 12;
    }
    BITMAPFILEHEADER fh = { 0x4D42, 54 + W * H * 4, 0, 0, 54 }; FILE* o = fopen(a[1], "wb"); fwrite(&fh, 14, 1, o); fwrite(&bi.bmiHeader, 40, 1, o); fwrite(px, 4, W * H, o); fclose(o); return 0;
}
