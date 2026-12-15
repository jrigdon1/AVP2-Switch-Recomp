// Menu changes (linker --wrap: the calls from other lifted files come here). Not linked into the unit tests.
#include "rt.h"
#include "rt_game.h"
#include "rt_host.h"
#include <stdlib.h>
/* cshell CBaseFolder: add a large text item (text id, command, help text id). The Options menu's "Graphics" entry is left out: resolution,
   renderer and detail settings are fixed by the port, and changing them there only breaks things. AVP2_GRAPHICSMENU=1 keeps it. */
void WRAP_ADDITEM(__real_)(CPU* c);
void WRAP_ADDITEM(__wrap_)(CPU* c)
{
    if (IARG(c, 0) == 0x12 && IARG(c, 1) == 0x22 && IARG(c, 2) == 0x8C && !getenv("AVP2_GRAPHICSMENU")) { c->r[0] = 0; c->r[4] += 16; return; }
    WRAP_ADDITEM(__real_)(c);
}
/* cshell OnCommandOn(action): "Message" (70) and "TeamMessage" (71) open the multiplayer chat box. Message sits on Enter, which is the controller's
   A button, and there is no multiplayer here, so both are ignored. Menus read Enter another way. AVP2_CHAT=1 keeps the chat box. */
void WRAP_COMMAND(__real_)(CPU* c);
void WRAP_COMMAND(__wrap_)(CPU* c)
{
    uint32_t a = IARG(c, 0);
    if ((a == 70 || a == 71) && !getenv("AVP2_CHAT")) { c->r[0] = 0; c->r[4] += 8; return; }
    WRAP_COMMAND(__real_)(c);
}
/* CLTGUIEditCtrl::Render(surface), the one text field class of all menu pages and message boxes. The blinking cursor is drawn while +0x68 (edited) and
   +0x20 (selected) are set: that is when the on-screen keyboard is wanted. +0x4c text, +0x5c its size, +0x60 cursor position. */
void WRAP_EDITDRAW(__real_)(CPU* c);
void WRAP_EDITDRAW(__wrap_)(CPU* c)
{
    uint32_t e = c->r[1];
    if (LD32(e + 0x68 + GA_EDITOFS) && LD32(e + 0x20 + GA_EDITOFS) && LD32(e + 0x4c + GA_EDITOFS))
        rt_text_seen(e, LD32(e + 0x4c + GA_EDITOFS), e + 0x60 + GA_EDITOFS, LD32(e + 0x5c + GA_EDITOFS));
    WRAP_EDITDRAW(__real_)(c);
}
/* The screen flash of damage and explosions (the cshell function behind CGameClientShell::FlashScreen). The game ADDS the flash colour to the whole picture, for a
   hit at 50 to 100% strength: orange, the colour of several damage types, turns all but the darkest scenes nearly white. Dimmed to AVP2_FLASH percent (default
   25; 100 = the original, 0 = none), so the scene stays visible behind it. Arguments: effect, red, green, blue (0..1), place x y z, range, times, flag. */
void WRAP_TINT(__real_)(CPU* c);
void WRAP_TINT(__wrap_)(CPU* c)
{
    static float k = -1.f;
    if (k < 0.f) { const char* s = getenv("AVP2_FLASH"); k = s && *s ? (float)atof(s) / 100.f : .25f; if (!(k >= 0.f)) k = 0.f; if (k > 1.f) k = 1.f; }
    for (uint32_t i = 1; i <= 3; ++i) { uint32_t a = c->r[4] + 4 + 4 * i, v = LD32(a); float f; memcpy(&f, &v, 4); f *= k; memcpy(&v, &f, 4); ST32(a, v); }
    WRAP_TINT(__real_)(c);
}
#ifdef GAME_MP
/* The Master Server Patch rewrites 14 places of lithtech.exe in memory (its function 120766b0); recompiled code does not see that. Thirteen are cosmetic
   (debug text into its console, traffic and draw counters, a finer frame timer, larger socket buffers, screenshots). The one that matters is 0x415aad: in a
   server message, object event 0x5b is handed to the client shell like event 0x51, with flag 0x10001. The same is done here, in the call that follows. */
void WRAP_PACKEND(__real_)(CPU* c);
void WRAP_PACKEND(__wrap_)(CPU* c)
{
    uint32_t sp = c->r[4];
    if (LD32(sp) == 0x00415aeeu && LD8(0x00415aadu) == 0xE8 && LD32(sp + 8 + 0x48) == 0x5b) {
        uint32_t mgr = LD32(0x004de30cu), sh = mgr ? LD32(mgr + 0x620) : 0;
        if (sh) {
            CPU s = *c; uint32_t obj;
            c->r[4] -= 4; ST32(c->r[4], sp + 8 + 0x28); c->r[4] -= 4; ST32(c->r[4], LD32(mgr + 0x1644)); c->r[4] -= 4; ST32(c->r[4], 0x00415aa5u);
            rt_call(c, 0x00404540u); obj = c->r[0]; c->r[4] = s.r[4];
            c->r[4] -= 4; ST32(c->r[4], obj); c->r[4] -= 4; ST32(c->r[4], 0x10001u); c->r[4] -= 4; ST32(c->r[4], 0x00415ae7u);
            c->r[1] = sh; rt_call(c, LD32(LD32(sh) + 0x68));
            memcpy(c->r, s.r, sizeof c->r);
        }
    }
    WRAP_PACKEND(__real_)(c);
}
#endif
