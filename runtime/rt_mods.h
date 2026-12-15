// Mod archives (rt_mods.c).
#ifndef AVP2_RT_MODS_H
#define AVP2_RT_MODS_H
#include <stdint.h>
#include <stddef.h>
int  rt_mods_line(const char* line, void (*add_arg)(const char*));   /* 1 = the line named archives (added with add_arg), 0 = something else */
int  rt_mod_find(const char* path, long size);                       /* a mod with entries to hide, or -1 */
void rt_mod_patch(int mod, long pos, uint8_t* buf, size_t n);
#endif
