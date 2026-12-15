// Extra .rez archives (mods) named by the user: PC = AVP2_MODS="A.REZ;B.REZ", Switch = lines in switch_args.txt. They go behind the game's own
// archives on the guest command line, and the engine searches the last archive first, so a mod's files replace the game's.
//   accepted: NAME.REZ   -rez NAME.REZ   rez=NAME.REZ   mod=NAME.REZ   (several -rez on a line too; names may hold spaces; a folder works as well)
//   looked up in: the game folder, mods/, custom/
// A mod's own cshell.dll / object.lto cannot run (the game's code is recompiled ahead of time). Those entries are hidden from the engine, which
// then takes the game's own: rt_files.c lets rt_mod_patch change the entry's name in what it reads.
#include "rt.h"
#include "rt_mods.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "rt_game.h"
static const char* const g_own[] = { GAME_REZ };
#define MAX_MODS (20 - (int)(sizeof g_own / sizeof g_own[0]))      /* the engine takes 20 archives, the game's own included */
static struct { char base[260]; long size; uint32_t off[16]; int n; } g_mod[20]; static int g_nmod;
static const char* base_of(const char* p) { const char* b = p; for (; *p; ++p) if (*p == '/' || *p == '\\') b = p + 1; return b; }
static uint32_t le32(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int scan_dir(FILE* f, long fsize, uint32_t pos, uint32_t size, int m, int depth, int* files)   /* 0 = not a readable archive */
{
    if (!size) return 1;
    if (depth > 16 || pos > (uint32_t)fsize || size > (uint32_t)fsize - pos || size > (64u << 20)) return 0;
    uint8_t* d = (uint8_t*)malloc(size); int ok = d && !fseek(f, (long)pos, SEEK_SET) && fread(d, 1, size, f) == size;
    for (uint32_t p = 0; ok && p < size;) {
        if (size - p < 17) { ok = 0; break; }
        uint32_t kind = le32(d + p), ipos = le32(d + p + 4), isize = le32(d + p + 8);
        if (kind == 1) {                           /* folder: position, size, time, name */
            const uint8_t* e = memchr(d + p + 16, 0, size - p - 16); if (!e) { ok = 0; break; }
            if (!scan_dir(f, fsize, ipos, isize, m, depth + 1, files)) { ok = 0; break; }
            p = (uint32_t)(e - d) + 1;
        } else if (kind == 0 && size - p > 28) {   /* file: position, size, time, id, type (reversed), number of keys, name, description, keys */
            uint32_t type = le32(d + p + 20), keys = le32(d + p + 24), nm = p + 28; ++*files;
            const uint8_t* e = memchr(d + nm, 0, size - nm); if (!e) { ok = 0; break; }
            uint32_t len = (uint32_t)(e - d) - nm; const uint8_t* e2 = memchr(e + 1, 0, (size_t)(d + size - e - 1)); if (!e2 || keys > size / 4) { ok = 0; break; }
            const char* name = (const char*)d + nm; uint32_t ty = type & 0xDFDFDFDFu;
            if (len && g_mod[m].n < 16 && ((ty == 0x444C4Cu && !strcasecmp(name, "CSHELL")) || (ty == 0x4C544Fu && !strcasecmp(name, "OBJECT")))) g_mod[m].off[g_mod[m].n++] = pos + nm + len - 1;
            p = (uint32_t)(e2 - d) + 1 + 4 * keys;
        } else ok = 0;
    }
    free(d); return ok;
}
static void one(const char* name, void (*add)(const char*))
{
    static const char* dirs[] = { "", "mods/", "custom/" }; char path[900], rel[600]; struct stat st; size_t i;
    for (i = 0; i < 3; ++i) { snprintf(rel, sizeof rel, "%s%s", dirs[i], name); snprintf(path, sizeof path, "%s/%s", rt_game_root(), rel); for (char* q = path; *q; ++q) if (*q == '\\') *q = '/'; if (!stat(path, &st)) break; }
    if (i == 3) { fprintf(stderr, "[mod] %s: NOT FOUND in the game folder, mods or custom\n", name); return; }
    if (g_nmod >= MAX_MODS) { fprintf(stderr, "[mod] %s: left out, at most %d mods\n", name, MAX_MODS); return; }
    for (int k = 0; k < g_nmod; ++k) if (!S_ISDIR(st.st_mode) && !strcasecmp(g_mod[k].base, base_of(path)) && g_mod[k].size == (long)st.st_size) { fprintf(stderr, "[mod] %s: named twice\n", name); return; }
    memset(&g_mod[g_nmod], 0, sizeof g_mod[0]); snprintf(g_mod[g_nmod].base, sizeof g_mod[0].base, "%s", base_of(path)); g_mod[g_nmod].size = (long)st.st_size;
    if (!S_ISDIR(st.st_mode)) {
        FILE* f = fopen(path, "rb"); uint8_t h[0x8B]; int files = 0;
        int ok = f && fread(h, 1, sizeof h, f) == sizeof h && h[0] == 0x0D && h[1] == 0x0A && h[0x7E] == 0x1A && le32(h + 0x7F) == 1 /* as the engine checks: the text in front differs (RezMgr, WinRez) */ && scan_dir(f, (long)st.st_size, le32(h + 0x83), le32(h + 0x87), g_nmod, 0, &files);
        if (f) fclose(f);
        if (!ok) { fprintf(stderr, "[mod] %s: not a readable .rez archive, left out\n", name); return; }
        fprintf(stderr, "[mod] %s: %d files%s\n", rel, files, g_mod[g_nmod].n ? "; it has program code of its own (cshell.dll / object.lto), which cannot run here: the game's own code is used" : "");
    } else fprintf(stderr, "[mod] %s: folder\n", rel);
    ++g_nmod;
    for (char* q = rel; *q; ++q) if (*q == '/') *q = '\\';
    add("-rez"); add(rel);
}
int rt_mods_line(const char* s, void (*add)(const char*))
{
    while (*s == ' ' || *s == '\t') ++s;
    size_t l = strlen(s); while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\r' || s[l - 1] == '\n')) --l;
    const char* end = s + l; int named = 0;
    if (!strncasecmp(s, "rez=", 4) || !strncasecmp(s, "mod=", 4)) { s += 4; named = 1; }
    else if (!strncasecmp(s, "-rez", 4) && (s[4] == ' ' || s[4] == '\t' || s[4] == '"')) named = 1;
    else { size_t k = l && s[l - 1] == '"' ? l - 1 : l; if (k < 5 || strncasecmp(s + k - 4, ".rez", 4) || s[0] == '+' || memchr(s, '=', k)) return 0; }
    while (s < end) {
        if (*s == ' ' || *s == '\t' || *s == ';' || *s == ',') { ++s; continue; }
        if (end - s > 4 && !strncasecmp(s, "-rez", 4) && (s[4] == ' ' || s[4] == '\t' || s[4] == '"')) { s += 4; continue; }
        const char* e; char name[400];
        if (*s == '"') { ++s; for (e = s; e < end && *e != '"'; ++e) {} }
        else for (e = s; e < end; ++e) {           /* up to ".rez", or to the next option for a folder */
            if (end - e >= 4 && !strncasecmp(e, ".rez", 4) && (e + 4 == end || strchr(" \t;,\"", e[4]))) { e += 4; break; }
            if (*e == ';' || *e == '"' || (*e == ' ' && e[1] == '-')) break;
        }
        snprintf(name, sizeof name, "%.*s", (int)(e - s), s); if (name[0]) one(name, add);
        s = e < end && *e == '"' ? e + 1 : e;
    }
    (void)named; return 1;
}
int rt_mod_find(const char* path, long size) { for (int i = 0; i < g_nmod; ++i) if (g_mod[i].n && g_mod[i].size == size && !strcasecmp(g_mod[i].base, base_of(path))) return i; return -1; }
void rt_mod_patch(int mod, long pos, uint8_t* buf, size_t n)
{
    for (int i = 0; i < g_mod[mod].n; ++i) { long o = (long)g_mod[mod].off[i] - pos; if (o >= 0 && o < (long)n) buf[o] = '~'; }
}
