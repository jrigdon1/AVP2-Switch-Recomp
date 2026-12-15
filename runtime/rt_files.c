// Win32 file system, directory enumeration, time, events/threads (handles only), module loading and resources.
// Win32 paths are mapped into a host directory: "C:\avp2\x" and relative paths -> <root>/x, other drives -> <root>/_win/<drive>/...
#define _GNU_SOURCE 1
#include "rt.h"
#include "rt_mods.h"
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define TRUNCATE_FILE(f, n) _chsize(_fileno(f), (long)(n))
#else
#include <unistd.h>
#define MKDIR(p) mkdir((p), 0777)
#define TRUNCATE_FILE(f, n) ftruncate(fileno(f), (off_t)(n))
#endif

#define INVALID_HANDLE 0xffffffffu
#define IMP(name) static uint32_t imp_##name(CPU* c)
#define UNUSED (void)c

static char g_root[512] = ".";
static char g_cwd[260];                                    /* virtual current directory below the root, '/' separated */
const char* rt_game_root(void) { return g_root; }
void rt_set_game_root(const char* dir) { strncpy(g_root, dir, sizeof g_root - 1); g_root[sizeof g_root - 1] = 0; }
/* a second folder for .rez archives that are not in the game folder (Primal Hunt uses AVP2's own archives) */
static char g_shared[512];
void rt_set_game_shared(const char* dir) { snprintf(g_shared, sizeof g_shared, "%s", dir); }
static int shared_rez(char* path, size_t n)       /* 1 = path now names the archive in that folder */
{
    size_t l = strlen(path); const char* b = strrchr(path, '/'); char p[600]; struct stat st;
    if (!g_shared[0] || !b || l < 4 || strcasecmp(path + l - 4, ".rez") || (size_t)(b - path) != strlen(g_root) || strncmp(path, g_root, (size_t)(b - path))) return 0;
    snprintf(p, sizeof p, "%s%s", g_shared, b); if (stat(p, &st) || S_ISDIR(st.st_mode)) return 0;
    static char seen[16][40]; static int ns; int k = 0; while (k < ns && strcasecmp(seen[k], b + 1)) ++k;
    if (k == ns && ns < 16 && strlen(b + 1) < 40) { strcpy(seen[ns++], b + 1); fprintf(stderr, "[file] %s is not in the game folder: using %s\n", b + 1, p); }
    snprintf(path, n, "%s", p); return 1;
}

static void gstr(uint32_t a, char* out, size_t n) { size_t i = 0; while (i + 1 < n && LD8(a + i)) { out[i] = (char)LD8(a + i); ++i; } out[i] = 0; }
static void put_cstr(uint32_t a, const char* s) { memcpy(g_mem + a, s, strlen(s) + 1); }

static void map_path(uint32_t gpath, char* out, size_t outn)
{
    char p[520]; gstr(gpath, p, sizeof p);
    for (char* q = p; *q; ++q) if (*q == '\\') *q = '/';
    const char* rel = p; int absolute = 0;
    if (!strncasecmp(p, "C:/avp2/", 8)) { rel = p + 8; absolute = 1; }
    else if (!strcasecmp(p, "C:/avp2")) { rel = ""; absolute = 1; }
    else if (p[0] && p[1] == ':') { snprintf(out, outn, "%s/_win/%c/%s", g_root, p[0] | 32, p[2] == '/' ? p + 3 : p + 2); return; }
    if (!absolute && g_cwd[0] && p[0] != '/') snprintf(out, outn, "%s/%s/%s", g_root, g_cwd, rel);
    else snprintf(out, outn, "%s/%s", g_root, rel);
}
uint32_t rt_map_guest_path(uint32_t gpath, char* out, size_t outn) { map_path(gpath, out, outn); return 1; }

static void mkdirs_for(const char* path)
{
    char b[600]; snprintf(b, sizeof b, "%s", path);
    for (char* q = b + 1; *q; ++q) if (*q == '/') { *q = 0; MKDIR(b); *q = '/'; }
}

/* ---------------- files ---------------- */
typedef struct { FILE* f; int used; char path[600]; uint32_t nwrites; uint64_t written; int rez; long pos, size; uint8_t* m; long cap; int mm, wr, dirty; } FileH;   /* writes: logged at close */
static FileH g_fh[256];
#define FH_BASE 0x100u
static FileH* fh_get(uint32_t h) { return (h >= FH_BASE && h < FH_BASE + 256u && g_fh[h - FH_BASE].used) ? &g_fh[h - FH_BASE] : NULL; }

/* .rez archives (opened for reading) go through a shared block cache: the C library reads 1 KB at a time on Switch, and
   each such read is an SD card request. Least recently used block goes first. */
#define RC_BLK (64u << 10)
#define RC_N 256                       /* 16 MB */
#define RC_HASH 1024
typedef struct { int fh; uint32_t blk, n, used; int next; } RcBlk;      /* fh -1 = empty, n = valid bytes */
static RcBlk g_rc[RC_N]; static uint8_t* g_rcmem; static int g_rchash[RC_HASH]; static uint32_t g_rcclock;
static uint64_t g_rc_calls, g_rc_bytes, g_rc_reads;
static uint32_t rc_h(int fh, uint32_t blk) { return (blk * 2654435761u >> 20 ^ (uint32_t)fh * 37u) % RC_HASH; }
static void rc_unlink(int i)
{
    int* p = &g_rchash[rc_h(g_rc[i].fh, g_rc[i].blk)];
    while (*p != i) p = &g_rc[*p].next;
    *p = g_rc[i].next; g_rc[i].fh = -1; g_rc[i].used = 0;
}
static void rc_open(FileH* h)          /* called for a file just opened for reading */
{
    size_t l = strlen(h->path); h->rez = 0;
    if (l < 4 || h->path[l - 4] != '.' || (h->path[l - 3] | 32) != 'r' || (h->path[l - 2] | 32) != 'e' || (h->path[l - 1] | 32) != 'z') return;
    if (!g_rcmem) {
        g_rcmem = (uint8_t*)malloc((size_t)RC_N * RC_BLK); if (!g_rcmem) return;
        for (int i = 0; i < RC_HASH; ++i) g_rchash[i] = -1;
        for (int i = 0; i < RC_N; ++i) g_rc[i].fh = -1;
    }
    if (fseek(h->f, 0, SEEK_END)) return;
    h->size = ftell(h->f); h->pos = 0; fseek(h->f, 0, SEEK_SET);
    setvbuf(h->f, NULL, _IONBF, 0);     /* whole blocks, straight into the cache */
    h->rez = 1; { int m = rt_mod_find(h->path, h->size); if (m >= 0) h->rez = 2 + m; }
}
static void rc_close(FileH* h) { int fh = (int)(h - g_fh); for (int i = 0; i < RC_N; ++i) if (g_rc[i].fh == fh) rc_unlink(i); h->rez = 0; }
static size_t rc_fill(FileH* h, uint8_t* dst, uint32_t blk, uint32_t n)
{
    if (fseek(h->f, (long)blk * (long)RC_BLK, SEEK_SET)) return 0;
    g_rc_reads++; return fread(dst, 1, n, h->f);
}
static size_t rc_read(FileH* h, uint8_t* dst, uint32_t n)
{
    int fh = (int)(h - g_fh); size_t done = 0; long p0 = h->pos;
    if (h->pos < 0 || h->pos >= h->size) return 0;
    if ((long)n > h->size - h->pos || n > 0x7fffffffu) n = (uint32_t)(h->size - h->pos);
    g_rc_calls++; g_rc_bytes += n;
    while (done < n) {
        uint32_t blk = (uint32_t)h->pos / RC_BLK, off = (uint32_t)h->pos % RC_BLK, left = n - (uint32_t)done;
        if (!off && left >= RC_BLK) {    /* whole blocks: straight into guest memory */
            uint32_t k = left / RC_BLK * RC_BLK; size_t got = rc_fill(h, dst + done, blk, k);
            done += got; h->pos += (long)got; if (got < k) break; continue;
        }
        int i = g_rchash[rc_h(fh, blk)];
        while (i >= 0 && !(g_rc[i].fh == fh && g_rc[i].blk == blk)) i = g_rc[i].next;
        if (i < 0) {
            i = 0; for (int k = 1; k < RC_N; ++k) if (g_rc[k].used < g_rc[i].used) i = k;
            if (g_rc[i].fh >= 0) rc_unlink(i);
            size_t got = rc_fill(h, g_rcmem + (size_t)i * RC_BLK, blk, RC_BLK);
            if (got <= off) break;       /* read error */
            uint32_t b = rc_h(fh, blk);
            g_rc[i].fh = fh; g_rc[i].blk = blk; g_rc[i].n = (uint32_t)got; g_rc[i].next = g_rchash[b]; g_rchash[b] = i;
        }
        g_rc[i].used = ++g_rcclock;
        if (off >= g_rc[i].n) break;
        uint32_t k = g_rc[i].n - off; if (k > left) k = left;
        memcpy(dst + done, g_rcmem + (size_t)i * RC_BLK + off, k); done += k; h->pos += (long)k;
    }
    if (h->rez >= 2) rt_mod_patch(h->rez - 2, p0, dst, done);
    return done;
}
void rt_rez_log(void)                  /* called now and then: archive reads since the last call */
{
    if (g_rc_calls) fprintf(stderr, "[file]   rez archives: %llu reads by the game, %llu KB, %llu file requests\n", (unsigned long long)g_rc_calls, (unsigned long long)(g_rc_bytes >> 10), (unsigned long long)g_rc_reads);
    g_rc_calls = g_rc_bytes = g_rc_reads = 0;
}

/* Every other file lives in memory while it is open (h->mm) and is written in one go when it is closed or flushed. The engine asks for or
   sets the file position around nearly every small write; through the C library each of those is an SD card request on Switch, so a save
   (3.5 MB, 4,898 writes) took 15 seconds. The new contents go to "<name>.new", which then takes the old file's place: the old save is only
   removed once the new one is complete. mf_recover finishes that if the program died in between. */
static uint64_t mf_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
static int mf_reserve(FileH* h, long n)
{
    if (n <= h->cap) return 1;
    long c = h->cap ? h->cap : 4096; while (c < n) c *= 2;
    uint8_t* m = (uint8_t*)realloc(h->m, (size_t)c); if (!m) return 0;
    h->m = m; h->cap = c; return 1;
}
static int mf_load(FileH* h)           /* the whole file into memory; h->f is closed afterwards */
{
    if (fseek(h->f, 0, SEEK_END)) return 0;
    long n = ftell(h->f); if (n < 0 || fseek(h->f, 0, SEEK_SET) || !mf_reserve(h, n ? n : 1)) return 0;
    setvbuf(h->f, NULL, _IONBF, 0);
    if (n && fread(h->m, 1, (size_t)n, h->f) != (size_t)n) { fseek(h->f, 0, SEEK_SET); return 0; }
    fclose(h->f); h->f = NULL; h->size = n; h->pos = 0; h->mm = 1; return 1;
}
static int mf_put(const char* path, const uint8_t* m, long n)
{
    FILE* f = fopen(path, "wb"); if (!f) return 0;
    setvbuf(f, NULL, _IOFBF, 64u << 10);
    int ok = !n || fwrite(m, 1, (size_t)n, f) == (size_t)n;
    if (fclose(f)) ok = 0;
    struct stat st; return ok && !stat(path, &st) && (long)st.st_size == n;
}
static int mf_flush(FileH* h)
{
    if (!h->mm || !h->wr || !h->dirty) return 1;
    uint64_t t0 = mf_ms(); char tmp[620]; snprintf(tmp, sizeof tmp, "%s.new", h->path); int ok = 0;
    if (mf_put(tmp, h->m, h->size)) {
        remove(h->path);               /* rename does not replace a file on Switch or Windows */
        ok = rename(tmp, h->path) == 0;
    } else remove(tmp);                /* card full: the old file stays as it was */
    if (!ok && errno != ENOSPC) { struct stat st; if (stat(h->path, &st)) ok = mf_put(h->path, h->m, h->size); }   /* the old file is gone but the new one could not take its name */
    if (ok) h->dirty = 0;
    fprintf(stderr, "[file] %s %s: %ld bytes in %u writes, %llu ms\n", ok ? "wrote" : "COULD NOT WRITE", h->path, h->size, h->nwrites, (unsigned long long)(mf_ms() - t0));
    return ok;
}
static void mf_recover(const char* path)   /* <path> is missing: is there a complete new version that was not renamed yet? */
{
    const char* e = strrchr(path, '.'); if (!e || strcasecmp(e, ".sav")) return;
    char tmp[620]; struct stat st; snprintf(tmp, sizeof tmp, "%s.new", path);
    if (!stat(tmp, &st) && st.st_size > 0 && !rename(tmp, path)) fprintf(stderr, "[file] recovered %s\n", path);
}
static void mf_exit(void) { for (int i = 0; i < 256; ++i) if (g_fh[i].used && g_fh[i].mm) mf_flush(&g_fh[i]); }

int rt_file_where(uint32_t hh, char* path, size_t n, uint32_t* pos)      /* host path and position of an open file (rt_audio.c streams) */
{
    FileH* h = fh_get(hh); if (!h) return 0;
    snprintf(path, n, "%s", h->path); *pos = (uint32_t)(h->rez || h->mm ? h->pos : ftell(h->f)); return 1;
}

IMP(CreateFileA)
{
    char path[600]; map_path(IARG(c, 0), path, sizeof path);
    uint32_t access = IARG(c, 1), disp = IARG(c, 4);
    int wr = (access & 0x40000000u) != 0;
    struct stat st; int exists = stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
    if (!exists && disp >= 3) { mf_recover(path); exists = stat(path, &st) == 0 && !S_ISDIR(st.st_mode); }
    if (!exists && disp == 3 && !wr && shared_rez(path, sizeof path)) exists = stat(path, &st) == 0;
    int fresh = disp == 1 || disp == 2 || disp == 5 || (disp == 4 && !exists);      /* starts empty */
    FILE* f = NULL;
    if (disp == 1 && exists) { rt_last_error = 80; return INVALID_HANDLE; }
    if ((disp == 3 || disp == 5) && !exists) { rt_last_error = 2; return INVALID_HANDLE; }
    if (disp < 1 || disp > 5) { rt_last_error = 87; return INVALID_HANDLE; }
    if (!exists) mkdirs_for(path);
    f = fopen(path, !exists ? "w+b" : fresh || wr ? "r+b" : "rb");                   /* an existing file keeps its contents until the new ones are written */
    if (!f) { rt_last_error = 5; return INVALID_HANDLE; }
    for (uint32_t i = 0; i < 256; ++i)
        if (!g_fh[i].used) {
            FileH* h = &g_fh[i]; 
            memset(h, 0, sizeof *h); h->used = 1; h->f = f; h->wr = wr || fresh; snprintf(h->path, sizeof h->path, "%s", path);
            static int reg; if (!reg) { reg = 1; atexit(mf_exit); }
            if (fresh) { fclose(f); h->f = NULL; h->mm = 1; h->dirty = exists && st.st_size > 0;   /* truncating an existing file is a change too */ }
            else {
                if (!h->wr) rc_open(h);
                if (!h->rez && (h->wr || st.st_size <= (16 << 20)) && !mf_load(h) && h->wr) { fclose(f); free(h->m); h->m = NULL; h->used = 0; rt_last_error = 8; return INVALID_HANDLE; }
            }
            rt_last_error = 0; return FH_BASE + i;
        }
    fclose(f); rt_last_error = 4; return INVALID_HANDLE;                  /* too many open files */
}
IMP(ReadFile)
{
    FileH* h = fh_get(IARG(c, 0)); uint32_t buf = IARG(c, 1), n = IARG(c, 2), pr = IARG(c, 3);
    if (!h) { rt_last_error = 6; return 0; }
    size_t got;
    if (h->mm) { long k = h->pos < h->size ? h->size - h->pos : 0; if ((uint32_t)k > n) k = (long)n; memcpy(g_mem + buf, h->m + (k ? h->pos : 0), (size_t)k); h->pos += k; got = (size_t)k; }
    else got = h->rez ? rc_read(h, g_mem + buf, n) : fread(g_mem + buf, 1, n, h->f);

    if (pr) ST32(pr, (uint32_t)got);
    return 1;
}
IMP(WriteFile)
{
    uint32_t hh = IARG(c, 0), buf = IARG(c, 1), n = IARG(c, 2), pw = IARG(c, 3);
    if (hh == 2 || hh == 3) { fwrite(g_mem + buf, 1, n, hh == 2 ? stdout : stderr); if (pw) ST32(pw, n); return 1; }
    FileH* h = fh_get(hh);
    if (!h) { rt_last_error = 6; return 0; }
    if (!h->wr || !h->mm) { rt_last_error = 5; if (pw) ST32(pw, 0); return 0; }
    size_t put = 0;
    if (n <= 0x20000000u && mf_reserve(h, h->pos + (long)n)) {
        if (h->pos > h->size) memset(h->m + h->size, 0, (size_t)(h->pos - h->size));
        memcpy(h->m + h->pos, g_mem + buf, n); h->pos += (long)n; if (h->pos > h->size) h->size = h->pos;
        h->dirty = 1; put = n;
    } else rt_last_error = 112;        /* disk full */
    h->nwrites++; h->written += put;
    if (pw) ST32(pw, (uint32_t)put);
    return put == n;
}
IMP(SetFilePointer)
{
    FileH* h = fh_get(IARG(c, 0)); uint32_t lo = IARG(c, 1), phi = IARG(c, 2), m = IARG(c, 3);
    if (!h) { rt_last_error = 6; return INVALID_HANDLE; }
    if (h->rez || h->mm) {
        long p = (long)(int32_t)lo + (m == 0 ? 0 : m == 1 ? h->pos : h->size);
        if (p < 0) { rt_last_error = 131; return INVALID_HANDLE; }
        h->pos = p; if (phi) ST32(phi, 0); return (uint32_t)p;
    }
    if (fseek(h->f, (long)(int32_t)lo, m == 0 ? SEEK_SET : m == 1 ? SEEK_CUR : SEEK_END)) { rt_last_error = 131; return INVALID_HANDLE; }
    if (phi) ST32(phi, 0);
    return (uint32_t)ftell(h->f);
}
IMP(GetFileSize)
{
    FileH* h = fh_get(IARG(c, 0)); uint32_t phi = IARG(c, 1);
    if (!h) { rt_last_error = 6; return INVALID_HANDLE; }
    if (h->rez || h->mm) { if (phi) ST32(phi, 0); return (uint32_t)h->size; }
    long pos = ftell(h->f); fseek(h->f, 0, SEEK_END); long n = ftell(h->f); fseek(h->f, pos, SEEK_SET);
    if (phi) ST32(phi, 0);
    return (uint32_t)n;
}
IMP(SetEndOfFile)
{
    FileH* h = fh_get(IARG(c, 0)); if (!h || !h->mm || !h->wr || !mf_reserve(h, h->pos)) return 0;
    if (h->pos > h->size) memset(h->m + h->size, 0, (size_t)(h->pos - h->size));
    if (h->size != h->pos) { h->size = h->pos; h->dirty = 1; }
    return 1;
}
IMP(FlushFileBuffers) { FileH* h = fh_get(IARG(c, 0)); if (h && !mf_flush(h)) { rt_last_error = 112; return 0; } return 1; }
IMP(CloseHandle)
{
    FileH* h = fh_get(IARG(c, 0));
    if (!h) rt_thread_close(IARG(c, 0));
    if (h) {
        int ok = mf_flush(h);
        if (h->rez) rc_close(h);
        if (h->f) fclose(h->f);
        free(h->m); h->m = NULL; h->used = 0;
        if (!ok) { rt_last_error = 112; return 0; }
    }
    return 1;
}
IMP(GetFileType) { uint32_t hh = IARG(c, 0); return fh_get(hh) ? 1u : (hh >= 1 && hh <= 3) ? 2u : 0u; }
IMP(SetStdHandle) { UNUSED; return 1; }
static void put_filetime(uint32_t p, time_t t) { uint64_t v = (uint64_t)t * 10000000ull + 116444736000000000ull; ST32(p, (uint32_t)v); ST32(p + 4, (uint32_t)(v >> 32)); }
IMP(GetFileTime)
{
    FileH* h = fh_get(IARG(c, 0)); if (!h) return 0;
    struct stat st; if (stat(h->path, &st)) return 0;
    for (int i = 1; i <= 3; ++i) if (IARG(c, i)) put_filetime(IARG(c, i), st.st_mtime);
    return 1;
}

/* ---------------- directories ---------------- */
typedef struct { DIR* d; char dir[600]; char pat[260]; int used; } FindH;
static FindH g_fd[32];
#define FD_BASE 0x2000u
static int wild(const char* p, const char* s)
{
    while (*p) {
        if (*p == '*') { while (*p == '*') ++p; if (!*p) return 1; for (; *s; ++s) if (wild(p, s)) return 1; return 0; }
        if (!*s) return 0;
        char a = *p, b = *s; if (a >= 'A' && a <= 'Z') a += 32; if (b >= 'A' && b <= 'Z') b += 32;
        if (a != '?' && a != b) return 0;
        ++p; ++s;
    }
    return !*s;
}
static int find_next(FindH* fd, uint32_t out)
{
    struct dirent* e;
    while ((e = readdir(fd->d))) {
        if (!wild(fd->pat, e->d_name)) continue;
        char full[900]; snprintf(full, sizeof full, "%s/%s", fd->dir, e->d_name);
        struct stat st; if (stat(full, &st)) continue;
        memset(g_mem + out, 0, 318);
        ST32(out, S_ISDIR(st.st_mode) ? 0x10u : 0x80u);
        put_filetime(out + 4, st.st_mtime); put_filetime(out + 12, st.st_mtime); put_filetime(out + 20, st.st_mtime);
        ST32(out + 28, 0); ST32(out + 32, (uint32_t)st.st_size);
        strncpy((char*)g_mem + out + 44, e->d_name, 259);
        return 1;
    }
    return 0;
}
IMP(FindFirstFileA)
{
    char path[900]; map_path(IARG(c, 0), path, sizeof path);
    { struct stat st; if (g_shared[0] && !strpbrk(path, "*?") && stat(path, &st)) shared_rez(path, sizeof path); }   /* the engine looks for an archive this way before it opens it */
    char* slash = strrchr(path, '/'); if (!slash) { rt_last_error = 3; return INVALID_HANDLE; }
    *slash = 0;
    for (uint32_t i = 0; i < 32; ++i) if (!g_fd[i].used) {
        FindH* fd = &g_fd[i];
        fd->d = opendir(path[0] ? path : "/");
        if (!fd->d) { rt_last_error = 3; return INVALID_HANDLE; }
        snprintf(fd->dir, sizeof fd->dir, "%s", path); snprintf(fd->pat, sizeof fd->pat, "%s", slash + 1);
        if (!find_next(fd, IARG(c, 1))) { closedir(fd->d); rt_last_error = 2; return INVALID_HANDLE; }
        fd->used = 1; return FD_BASE + i;
    }
    rt_last_error = 4; return INVALID_HANDLE;
}
IMP(FindNextFileA)
{
    uint32_t h = IARG(c, 0);
    if (h < FD_BASE || h >= FD_BASE + 32 || !g_fd[h - FD_BASE].used) { rt_last_error = 6; return 0; }
    if (!find_next(&g_fd[h - FD_BASE], IARG(c, 1))) { rt_last_error = 18; return 0; }
    return 1;
}
IMP(FindClose) { uint32_t h = IARG(c, 0); if (h >= FD_BASE && h < FD_BASE + 32 && g_fd[h - FD_BASE].used) { closedir(g_fd[h - FD_BASE].d); g_fd[h - FD_BASE].used = 0; } return 1; }

static void to_backslash(char* s) { for (; *s; ++s) if (*s == '/') *s = '\\'; }
IMP(GetCurrentDirectoryA)
{
    char b[400]; snprintf(b, sizeof b, "C:\\avp2%s%s", g_cwd[0] ? "\\" : "", g_cwd); to_backslash(b);
    uint32_t n = (uint32_t)strlen(b), cap = IARG(c, 0);
    if (n + 1 > cap) return n + 1;
    put_cstr(IARG(c, 1), b); return n;
}
IMP(SetCurrentDirectoryA)
{
    char p[300]; gstr(IARG(c, 0), p, sizeof p);
    for (char* q = p; *q; ++q) if (*q == '\\') *q = '/';
    const char* rel = p;
    if (!strncasecmp(p, "C:/avp2", 7)) { rel = p + 7; if (*rel == '/') ++rel; snprintf(g_cwd, sizeof g_cwd, "%s", rel); }
    else if (p[0] && p[1] == ':') return 1;
    else if (!strcmp(p, ".") || !*p) { }
    else if (g_cwd[0]) { char t[300]; snprintf(t, sizeof t, "%s/%s", g_cwd, p); snprintf(g_cwd, sizeof g_cwd, "%s", t); }
    else snprintf(g_cwd, sizeof g_cwd, "%s", p);
    size_t n = strlen(g_cwd); while (n && g_cwd[n - 1] == '/') g_cwd[--n] = 0;
    return 1;
}
IMP(GetFullPathNameA)
{
    char p[300], b[600]; gstr(IARG(c, 0), p, sizeof p);
    for (char* q = p; *q; ++q) if (*q == '/') *q = '\\';
    if (p[0] && p[1] == ':') snprintf(b, sizeof b, "%s", p);
    else snprintf(b, sizeof b, "C:\\avp2\\%s%s%s", g_cwd, g_cwd[0] ? "/" : "", p);
    to_backslash(b);
    uint32_t n = (uint32_t)strlen(b);
    if (n + 1 > IARG(c, 1)) return n + 1;
    put_cstr(IARG(c, 2), b);
    if (IARG(c, 3)) { const char* s = strrchr(b, '\\'); ST32(IARG(c, 3), IARG(c, 2) + (uint32_t)(s ? s + 1 - b : 0)); }
    return n;
}
IMP(GetDriveTypeA) { UNUSED; return 3; }
IMP(GetDiskFreeSpaceA) { ST32(IARG(c, 1), 8); ST32(IARG(c, 2), 512); ST32(IARG(c, 3), 1000000); ST32(IARG(c, 4), 2000000); return 1; }
IMP(GetTempPathA)
{
    const char* t = "C:\\TEMP\\"; uint32_t n = 8;
    if (n + 1 > IARG(c, 0)) return n + 1;
    put_cstr(IARG(c, 1), t); return n;
}
IMP(GetTempFileNameA)
{
    char dir[260], pre[8], out[300]; gstr(IARG(c, 0), dir, sizeof dir); gstr(IARG(c, 1), pre, 4);
    uint32_t u = IARG(c, 2) ? IARG(c, 2) : 1;
    snprintf(out, sizeof out, "%s%s%s%04X.tmp", dir, (dir[0] && dir[strlen(dir) - 1] != '\\') ? "\\" : "", pre, u & 0xffff);
    put_cstr(IARG(c, 3), out); return u;
}
IMP(GetEnvironmentVariableA) { UNUSED; rt_last_error = 203; return 0; }
IMP(SetEnvironmentVariableA) { UNUSED; return 1; }

/* ---------------- time ---------------- */
static void put_systime(uint32_t p, const struct tm* t, uint32_t ms)
{
    ST16(p, (uint32_t)t->tm_year + 1900u); ST16(p + 2, (uint32_t)t->tm_mon + 1u); ST16(p + 4, (uint32_t)t->tm_wday); ST16(p + 6, (uint32_t)t->tm_mday);
    ST16(p + 8, (uint32_t)t->tm_hour); ST16(p + 10, (uint32_t)t->tm_min); ST16(p + 12, (uint32_t)t->tm_sec); ST16(p + 14, ms);
}
IMP(GetLocalTime) { uint64_t u = rt_wall_us(); time_t t = (time_t)(u / 1000000u); put_systime(IARG(c, 0), localtime(&t), (uint32_t)(u / 1000u % 1000u)); return 0; }
IMP(GetSystemTime) { uint64_t u = rt_wall_us(); time_t t = (time_t)(u / 1000000u); put_systime(IARG(c, 0), gmtime(&t), (uint32_t)(u / 1000u % 1000u)); return 0; }
static uint64_t rd_ft(uint32_t p) { return (uint64_t)LD32(p) | ((uint64_t)LD32(p + 4) << 32); }
IMP(FileTimeToSystemTime)
{
    uint64_t v = rd_ft(IARG(c, 0)); time_t t = (time_t)((v - 116444736000000000ull) / 10000000ull);
    put_systime(IARG(c, 1), gmtime(&t), (uint32_t)((v / 10000u) % 1000u)); return 1;
}
IMP(FileTimeToLocalFileTime) { uint32_t s = IARG(c, 0), d = IARG(c, 1); ST32(d, LD32(s)); ST32(d + 4, LD32(s + 4)); return 1; }
IMP(FileTimeToDosDateTime)
{
    uint64_t v = rd_ft(IARG(c, 0)); time_t t = (time_t)((v - 116444736000000000ull) / 10000000ull); struct tm* m = gmtime(&t);
    ST16(IARG(c, 1), ((uint32_t)(m->tm_year - 80) << 9) | ((uint32_t)(m->tm_mon + 1) << 5) | (uint32_t)m->tm_mday);
    ST16(IARG(c, 2), ((uint32_t)m->tm_hour << 11) | ((uint32_t)m->tm_min << 5) | (uint32_t)(m->tm_sec / 2));
    return 1;
}
IMP(GetTimeZoneInformation) { memset(g_mem + IARG(c, 0), 0, 172); return 0; }


/* ---------------- misc ---------------- */
IMP(OutputDebugStringA) { char b[400]; gstr(IARG(c, 0), b, sizeof b);
    static uint32_t nsym; if ((strstr(b, "ymbol not found") || strstr(b, "duplicate symbol")) && ++nsym > 10) return 0;   /* Primal Hunt: 2,000 lines about its own data files */
    fprintf(stderr, "[OutputDebugString] %s", b);
    static int trace = -1; if (trace < 0) { const char* e = getenv("AVP2_NETLOG"); trace = e && atoi(e) > 1; }
    if (trace && strstr(b, "isconnect")) {                               /* test aid: which game code ended the connection */
        fprintf(stderr, "[net]  called from"); for (uint32_t i = 0, k = 0; i < 6000 && k < 400; ++i) { uint32_t v = LD32(c->r[4] + 4 * i); if ((v >= 0x401000u && v < 0x4d0000u) || (v >= 0x11001000u && v < 0x11195000u) || (v >= 0x12001000u && v < 0x12240000u)) { fprintf(stderr, " %08x", v); ++k; } }
        fprintf(stderr, "\n"); }
    return 0; }
IMP(DebugBreak) { UNUSED; fprintf(stderr, "\nguest executed DebugBreak\n"); abort(); return 0; }
IMP(LocalFree) { uint32_t h = IARG(c, 0); if (h >= RT_HEAP_BASE) rt_free(h); return 0; }
static uint32_t msg_text(uint32_t hmod, uint32_t id, uint32_t* is_unicode);
/* Expands FormatMessage escapes/inserts of tmpl into out. args_ptr: guest address of the DWORD argument array
   (FORMAT_MESSAGE_ARGUMENT_ARRAY) or of a guest va_list (a pointer to the stacked arguments). */
static void fm_expand(const char* tmpl, char* out, size_t cap, uint32_t flags, uint32_t args_ptr)
{
    uint32_t argv = 0;
    if (args_ptr) argv = (flags & 0x2000u) ? args_ptr : LD32(args_ptr);
    size_t o = 0;
#define FM_PUT(ch) do { if (o + 1 < cap) out[o++] = (char)(ch); } while (0)
    for (const char* p = tmpl; *p; ) {
        if (*p != '%' || (flags & 0x200u)) { FM_PUT(*p++); continue; }   /* IGNORE_INSERTS copies verbatim */
        ++p;
        if (*p == '0') break;
        if (*p == 'n') { FM_PUT('\r'); FM_PUT('\n'); ++p; continue; }
        if (*p == 'r') { FM_PUT('\r'); ++p; continue; }
        if (*p == 't') { FM_PUT('\t'); ++p; continue; }
        if (*p >= '1' && *p <= '9') {
            int idx = *p++ - '0';
            if (*p >= '0' && *p <= '9') idx = idx * 10 + (*p++ - '0');
            char fmt[32] = "s";
            if (*p == '!') {
                const char* e = strchr(p + 1, '!');
                if (e && (size_t)(e - p - 1) < sizeof fmt - 1) { memcpy(fmt, p + 1, (size_t)(e - p - 1)); fmt[e - p - 1] = 0; p = e + 1; }
            }
            uint32_t v = argv ? LD32(argv + 4u * (uint32_t)(idx - 1)) : 0;
            char conv = fmt[strlen(fmt) - 1], hf[40], buf[512];
            char clean[32]; size_t k = 0;                             /* drop size modifiers: values are 32-bit */
            for (const char* f = fmt; *f && k < sizeof clean - 1; ++f) if (*f != 'l' && *f != 'h' && *f != 'w') clean[k++] = *f;
            clean[k] = 0;
            snprintf(hf, sizeof hf, "%%%s", clean);
            if (conv == 's' || conv == 'S') { char s[400]; if (v) gstr(v, s, sizeof s); else strcpy(s, "(null)"); snprintf(buf, sizeof buf, hf, s); }
            else snprintf(buf, sizeof buf, hf, (unsigned)v);
            for (const char* b = buf; *b; ++b) FM_PUT(*b);
            continue;
        }
        if (*p) FM_PUT(*p++);                                         /* %% %. %! %space -> literal */
    }
#undef FM_PUT
    out[o] = 0;
}
IMP(FormatMessageA)
{
    uint32_t flags = IARG(c, 0), src = IARG(c, 1), id = IARG(c, 2), out = IARG(c, 4), size = IARG(c, 5), args = IARG(c, 6);
    char tmpl[1024], msg[2048]; tmpl[0] = msg[0] = 0;
    if (flags & 0x400u) {                                     /* FORMAT_MESSAGE_FROM_STRING */
        gstr(src, tmpl, sizeof tmpl);
    } else {
        uint32_t uni = 0, t = (flags & 0x800u) ? msg_text(src, id, &uni) : 0;
        if (t) {
            uint32_t i = 0;
            if (uni) for (; i < 1023 && LD16(t + 2 * i); ++i) tmpl[i] = (char)(LD16(t + 2 * i) < 0x100 ? LD16(t + 2 * i) : '?');
            else for (; i < 1023 && LD8(t + i); ++i) tmpl[i] = (char)LD8(t + i);
            tmpl[i] = 0;
        } else if (flags & 0x800u) { rt_last_error = 317; return 0; }   /* ERROR_MR_MID_NOT_FOUND */
        else { snprintf(msg, sizeof msg, "Win32 error %u", id); flags |= 0x200u; }
    }
    if (tmpl[0]) fm_expand(tmpl, msg, sizeof msg, flags, args);
    if (getenv("AVP2_TRACE")) fprintf(stderr, "[FormatMessageA] flags=%#x -> \"%s\"\n", flags, msg);
    uint32_t n = (uint32_t)strlen(msg);
    if (flags & 0x100u) { uint32_t p = rt_malloc(n + 1); put_cstr(p, msg); ST32(out, p); return n; }
    if (size < n + 1) { rt_last_error = 122; return 0; }
    put_cstr(out, msg); return n;
}
static uint32_t compare_str(uint32_t flags, uint32_t a, uint32_t na, uint32_t b, uint32_t nb, int wide)
{
    if (na == 0xffffffffu) { na = 0; while (wide ? LD16(a + 2 * na) : LD8(a + na)) ++na; }
    if (nb == 0xffffffffu) { nb = 0; while (wide ? LD16(b + 2 * nb) : LD8(b + nb)) ++nb; }
    for (uint32_t i = 0; i < na || i < nb; ++i) {
        uint32_t x = i < na ? (wide ? LD16(a + 2 * i) : LD8(a + i)) : 0, y = i < nb ? (wide ? LD16(b + 2 * i) : LD8(b + i)) : 0;
        if (flags & 1u) { if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; }
        if (x != y) return x < y ? 1u : 3u;
    }
    return 2;
}
IMP(CompareStringA) { return compare_str(IARG(c, 1), IARG(c, 2), IARG(c, 3), IARG(c, 4), IARG(c, 5), 0); }
IMP(CompareStringW) { return compare_str(IARG(c, 1), IARG(c, 2), IARG(c, 3), IARG(c, 4), IARG(c, 5), 1); }

/* ---------------- modules ---------------- */
typedef struct { char name[64]; uint32_t base, size; int has_code; } Module;
static Module g_mod[16];
static int g_nmod;
#define MOD_RENDERER 0x00C00000u
#define MOD_ARENA    0x10000000u                           /* DLLs live between here and the heap */

static const Module* mod_by_base(uint32_t b) { for (int i = 0; i < g_nmod; ++i) if (g_mod[i].base == b) return &g_mod[i]; return NULL; }
static uint32_t res_base(uint32_t h) { return (!h || h == rt_image_base()) ? rt_image_base() : (mod_by_base(h) ? h : 0); }
static int range_free(uint32_t lo, uint32_t size)
{
    if ((uint64_t)lo + size > RT_HEAP_BASE) return 0;
    if (lo < rt_image_base() + rt_image_size() && rt_image_base() < lo + size) return 0;
    for (int i = 0; i < g_nmod; ++i) if (lo < g_mod[i].base + g_mod[i].size && g_mod[i].base < lo + size) return 0;
    return 1;
}
const char* rt_module_describe(uint32_t addr)
{
    static char buf[120];
    for (int i = 0; i < g_nmod; ++i)
        if (addr >= g_mod[i].base && addr < g_mod[i].base + g_mod[i].size) {
            snprintf(buf, sizeof buf, "module %s +0x%x (%s)", g_mod[i].name, addr - g_mod[i].base, g_mod[i].has_code == 2 ? "lifted code" : g_mod[i].has_code ? "native code that has not been lifted" : "resource data");
            return buf;
        }
    return NULL;
}

static uint32_t g_rend_export[3];

static uint8_t* read_file(const char* path, size_t* n)
{
    FILE* f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* b = (uint8_t*)malloc((size_t)len);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); return NULL; }
    fclose(f); *n = (size_t)len; return b;
}
IMP(LoadLibraryA)
{
    char p[300]; gstr(IARG(c, 0), p, sizeof p);
    const char* base = p; for (const char* q = p; *q; ++q) if (*q == '\\' || *q == '/') base = q + 1;
    { const char* t = getenv("AVP2_TRACE"); if (t && !strncmp(t, "after:", 6) && !strcasecmp(base, t + 6)) rt_trace = 1; }
    fprintf(stderr, "[LoadLibraryA] %s -> ", p);
    if (!strcasecmp(base, "d3d.ren") && (getenv("AVP2_HOSTREN") || !rt_find_lifted("d3d.ren"))) { fprintf(stderr, "host renderer (rt_render.c)\n"); return MOD_RENDERER; }
    /* Bink/Smacker video players are native DLLs: report them missing, so the engine's own fallback runs
       ("Unable to find Binkw32.dll, video playback disabled.") and movies are skipped */
    if (!strcasecmp(base, "binkw32.dll") || !strcasecmp(base, "smackw32.dll")) {
        fprintf(stderr, "not provided (video playback disabled on this host)\n"); rt_last_error = 126; return 0;
    }
    for (int i = 0; i < g_nmod; ++i) if (!strcasecmp(g_mod[i].name, base)) { fprintf(stderr, "already loaded at 0x%08x\n", g_mod[i].base); return g_mod[i].base; }
    char path1[900], path2[900]; map_path(IARG(c, 0), path1, sizeof path1); snprintf(path2, sizeof path2, "%s/%s", g_root, base);
    size_t n = 0; const char* used = path1; uint8_t* raw = read_file(path1, &n);
    if (!raw) { used = path2; raw = read_file(path2, &n); }
    if (!raw) { fprintf(stderr, "NOT FOUND (looked for %s)\n", path1); rt_last_error = 126; return 0; }
    uint32_t pref, size; int has_code;
    if (g_nmod >= 16 || rt_pe_info(raw, n, &pref, &size, &has_code)) { fprintf(stderr, "not a loadable PE file (%s)\n", used); free(raw); rt_last_error = 193; return 0; }
    const RtLiftedModule* lm = has_code ? rt_find_lifted(base) : NULL;
    uint32_t load = 0;
    if (lm) {                                                 /* lifted code is fixed to the address it was lifted for */
        uint32_t pe = *(const uint32_t*)(raw + 0x3c), stamp = *(const uint32_t*)(raw + pe + 8);
        if (stamp != lm->timestamp || size != lm->size) {
            fprintf(stderr, "lifted module does not match this file (%s: timestamp %08x size %x, lifted %08x/%x) - re-lift it\n", used, stamp, size, lm->timestamp, lm->size);
            free(raw); rt_last_error = 193; return 0;
        }
        if (!range_free(lm->base, size)) { fprintf(stderr, "lifted base 0x%08x is already in use\n", lm->base); free(raw); rt_last_error = 8; return 0; }
        load = lm->base;
    }
    else if (pref >= MOD_ARENA && range_free(pref, size)) load = pref;
    else for (uint32_t cand = MOD_ARENA; cand + size <= RT_HEAP_BASE; cand += 0x00100000u) if (range_free(cand, size)) { load = cand; break; }
    uint32_t b2, s2, entry;
    if (!load || rt_map_image(raw, n, load, &b2, &s2, &entry)) { fprintf(stderr, "cannot map (%s)\n", used); free(raw); rt_last_error = 8; return 0; }
    free(raw);
    Module* m = &g_mod[g_nmod++];
    snprintf(m->name, sizeof m->name, "%s", base); m->base = b2; m->size = s2; m->has_code = has_code ? (lm ? 2 : 1) : 0;
    fprintf(stderr, "mapped %s at 0x%08x (%u KB, %s)\n", used, b2, s2 >> 10, lm ? "lifted" : has_code ? "contains native code that is NOT lifted yet" : "resources only");
    if (lm) {
        rt_bind_module_imports(lm->imports, lm->nimports, lm->name);
        /* DllMain(hinst, DLL_PROCESS_ATTACH, 0): stdcall, called on the guest stack below this import's frame */
        uint32_t esp = c->r[4], ebx = c->r[3], ebp = c->r[5], esi = c->r[6], edi = c->r[7];
        c->r[4] -= 16; ST32(c->r[4], 0xdeadd11u); ST32(c->r[4] + 4, b2); ST32(c->r[4] + 8, 1); ST32(c->r[4] + 12, 0);
        fprintf(stderr, "[LoadLibraryA] %s: DllMain(PROCESS_ATTACH) at 0x%08x\n", lm->name, entry);
        rt_call(c, entry);
        uint32_t ok = c->r[0];
        if (c->r[4] != esp) fprintf(stderr, "[LoadLibraryA] %s: DllMain left esp off by %d\n", lm->name, (int)(c->r[4] - esp));
        c->r[4] = esp; c->r[3] = ebx; c->r[5] = ebp; c->r[6] = esi; c->r[7] = edi;
        fprintf(stderr, "[LoadLibraryA] %s: DllMain returned %u\n", lm->name, ok);
        if (!ok) { --g_nmod; rt_last_error = 1114; return 0; }   /* ERROR_DLL_INIT_FAILED */
    }
    return b2;
}
IMP(FreeLibrary) { UNUSED; return 1; }
IMP(GetModuleHandleA)
{
    uint32_t n = IARG(c, 0);
    if (!n) return rt_image_base();
    char p[260]; gstr(n, p, sizeof p);
    const char* base = p; for (const char* q = p; *q; ++q) if (*q == '\\' || *q == '/') base = q + 1;
    if (!strcasecmp(base, "lithtech.exe")) return rt_image_base();
    for (int i = 0; i < g_nmod; ++i) if (!strcasecmp(g_mod[i].name, base)) return g_mod[i].base;
    return 0;
}
static uint32_t find_export(uint32_t base, const char* want)
{
    uint32_t pe = LD32(base + 0x3c), dir = LD32(base + pe + 24 + 96), dsz = LD32(base + pe + 24 + 96 + 4);
    if (!dir) return 0;
    uint32_t nn = LD32(base + dir + 24), funcs = LD32(base + dir + 28), names = LD32(base + dir + 32), ords = LD32(base + dir + 36);
    for (uint32_t i = 0; i < nn; ++i) {
        char nm[100]; gstr(base + LD32(base + names + 4 * i), nm, sizeof nm);
        if (!strcmp(nm, want)) {
            uint32_t rva = LD32(base + funcs + 4 * LD16(base + ords + 2 * i));
            return (rva >= dir && rva < dir + dsz) ? 0 : base + rva;       /* forwarded exports are not supported */
        }
    }
    return 0;
}
IMP(GetProcAddress)
{
    uint32_t mod = IARG(c, 0), np = IARG(c, 1);
    if (np < 0x10000u) { fprintf(stderr, "[GetProcAddress] ordinal %u -> not supported\n", np); rt_last_error = 127; return 0; }
    char nm[80]; gstr(np, nm, sizeof nm);
    fprintf(stderr, "[GetProcAddress] %s -> ", nm);
    if (mod == MOD_RENDERER) {
        static const char* names[3] = { "RenderDLLSetup", "GetSupportedModes", "FreeModeList" };
        static const RtImpFn fns[3] = { rt_rend_RenderDLLSetup, rt_rend_GetSupportedModes, rt_rend_FreeModeList };
        for (int i = 0; i < 3; ++i) if (!strcmp(nm, names[i])) {
            if (!g_rend_export[i]) g_rend_export[i] = rt_register_hostfn(names[i], fns[i], 0);
            fprintf(stderr, "host 0x%08x\n", g_rend_export[i]); return g_rend_export[i];
        }
    } else if (mod_by_base(mod)) {
        uint32_t a = find_export(mod, nm);
        if (a) { fprintf(stderr, "0x%08x (in %s)\n", a, mod_by_base(mod)->name); return a; }
    }
    fprintf(stderr, "not found\n"); rt_last_error = 127; return 0;
}

/* ---------------- resources (walk a loaded module's .rsrc tree in guest memory) ---------------- */
static uint32_t rs_root(uint32_t base)
{
    if (!base) return 0;
    uint32_t pe = LD32(base + 0x3c), rva = LD32(base + pe + 24 + 96 + 2 * 8);
    return rva ? base + rva : 0;
}
static int is_intres(uint32_t v) { return (v >> 16) == 0; }
static uint32_t rs_lookup(uint32_t root, uint32_t dir_off, uint32_t id_or_ptr)
{
    uint32_t dir = root + dir_off, nn = LD16(dir + 12), ni = LD16(dir + 14), e = dir + 16;
    char want[64] = {0}; uint32_t want_id = 0; int by_name = 0;
    if (is_intres(id_or_ptr)) want_id = id_or_ptr;
    else { gstr(id_or_ptr, want, sizeof want); if (want[0] == '#') want_id = (uint32_t)atoi(want + 1); else by_name = 1; }
    for (uint32_t i = 0; i < nn + ni; ++i, e += 8) {
        uint32_t nameid = LD32(e), off = LD32(e + 4);
        if (i < nn) {
            if (!by_name) continue;
            uint32_t s = root + (nameid & 0x7fffffffu), len = LD16(s); char t[64]; uint32_t k = 0;
            for (; k < len && k < 63; ++k) t[k] = (char)LD16(s + 2 + 2 * k);
            t[k] = 0;
            if (!strcasecmp(t, want)) return off;
        } else if (!by_name && nameid == want_id) return off;
    }
    return 0;
}
static uint32_t rs_find(uint32_t base, uint32_t name, uint32_t type)
{
    uint32_t root = rs_root(base); if (!root) return 0;
    uint32_t t = rs_lookup(root, 0, type); if (!t || !(t & 0x80000000u)) return 0;
    uint32_t n = rs_lookup(root, t & 0x7fffffffu, name); if (!n || !(n & 0x80000000u)) return 0;
    uint32_t dir = root + (n & 0x7fffffffu);
    if (LD16(dir + 12) + LD16(dir + 14) == 0) return 0;
    return root + LD32(dir + 16 + 4);                                      /* IMAGE_RESOURCE_DATA_ENTRY of the first language */
}
uint32_t rt_find_resource(uint32_t hmod, uint32_t name, uint32_t type, uint32_t* size)
{
    uint32_t b = res_base(hmod), e = b ? rs_find(b, name, type) : 0;
    if (!e) return 0;
    if (size) *size = LD32(e + 4);
    return b + LD32(e);
}
IMP(FindResourceA) { uint32_t b = res_base(IARG(c, 0)); uint32_t e = b ? rs_find(b, IARG(c, 1), IARG(c, 2)) : 0; if (!e) rt_last_error = 1814; return e; }
IMP(LoadResource) { uint32_t b = res_base(IARG(c, 0)), e = IARG(c, 1); return (b && e) ? b + LD32(e) : 0; }
IMP(LockResource) { return IARG(c, 0); }
IMP(SizeofResource) { uint32_t e = IARG(c, 1); return e ? LD32(e + 4) : 0; }
uint32_t rt_load_string(uint32_t hmod, uint32_t id, uint32_t buf, uint32_t cch)
{
    uint32_t b = res_base(hmod); if (!b || cch == 0) return 0;
    uint32_t e = rs_find(b, (id >> 4) + 1, 6);                              /* RT_STRING blocks hold 16 strings */
    if (!e) return 0;
    uint32_t p = b + LD32(e);
    for (uint32_t i = 0; i < (id & 15u); ++i) p += 2 + 2 * LD16(p);
    uint32_t len = LD16(p), n = len < cch - 1 ? len : cch - 1;
    for (uint32_t i = 0; i < n; ++i) { uint32_t u = LD16(p + 2 + 2 * i); ST8(buf + i, u < 0x100 ? u : '?'); }
    ST8(buf + n, 0);
    return n;
}
/* RT_MESSAGETABLE (type 11): blocks of [low id, high id, offset]; entries are [length, flags(1=unicode), text] */
static uint32_t msg_text(uint32_t hmod, uint32_t id, uint32_t* is_unicode)
{
    uint32_t b = res_base(hmod); if (!b) return 0;
    uint32_t e = rs_find(b, 1, 11); if (!e) return 0;
    uint32_t data = b + LD32(e), nb = LD32(data);
    for (uint32_t i = 0; i < nb; ++i) {
        uint32_t lo = LD32(data + 4 + 12 * i), hi = LD32(data + 8 + 12 * i), off = LD32(data + 12 + 12 * i);
        if (id < lo || id > hi) continue;
        uint32_t ent = data + off;
        for (uint32_t k = lo; k < id; ++k) ent += LD16(ent);
        *is_unicode = LD16(ent + 2) & 1u;
        return ent + 4;
    }
    return 0;
}


/* ---------------- more file system: the imports cshell.dll needs ---------------- */
static uint32_t g_error_mode;
IMP(SetErrorMode) { uint32_t old = g_error_mode; g_error_mode = IARG(c, 0); return old; }
static uint32_t fh_new(FILE* f, const char* path, int wr)
{
    for (uint32_t i = 0; i < 256; ++i)
        if (!g_fh[i].used) {
            FileH* h = &g_fh[i]; memset(h, 0, sizeof *h); h->used = 1; h->f = f; h->wr = wr; snprintf(h->path, sizeof h->path, "%s", path);
            if (!mf_load(h) && wr) { fclose(f); free(h->m); h->m = NULL; h->used = 0; return INVALID_HANDLE; }
            return FH_BASE + i;
        }
    fclose(f); return INVALID_HANDLE;
}
IMP(OpenFile)              /* (name, OFSTRUCT*, style): 16-bit era API, used mostly with OF_EXIST */
{
    char path[600]; map_path(IARG(c, 0), path, sizeof path);
    uint32_t of = IARG(c, 1), style = IARG(c, 2);
    char gname[128]; gstr(IARG(c, 0), gname, sizeof gname);
    if (of) { memset(g_mem + of, 0, 136); ST8(of, 136); ST8(of + 1, 1); put_cstr(of + 8, gname); }
    struct stat st; int exists = stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
    uint32_t err = 0, ret = INVALID_HANDLE;
    if (style & 0x0200u) { ret = remove(path) == 0 ? 1u : INVALID_HANDLE; if (ret == INVALID_HANDLE) err = 2; }   /* OF_DELETE */
    else if (style & 0x4000u) { ret = exists ? 1u : INVALID_HANDLE; if (!exists) err = 2; }                  /* OF_EXIST */
    else if (style & 0x2000u) { ret = exists ? 1u : INVALID_HANDLE; if (!exists) err = 2; }                  /* OF_PARSE: just fill the struct */
    else {
        FILE* f = NULL;
        if (style & 0x1000u) { mkdirs_for(path); f = fopen(path, "w+b"); }                                  /* OF_CREATE */
        else if (!exists) err = 2;
        else f = fopen(path, (style & 3u) ? "r+b" : "rb");
        if (f) { ret = fh_new(f, path, (style & 0x1003u) != 0); if (ret == INVALID_HANDLE) err = 4; }
        else if (!err) err = 5;
    }
    if (of) ST16(of + 2, err);
    rt_last_error = err;
    return ret;
}
IMP(CreateDirectoryA)
{
    char path[600]; map_path(IARG(c, 0), path, sizeof path);
    size_t n = strlen(path); while (n > 1 && path[n - 1] == '/') path[--n] = 0;
    struct stat st; if (stat(path, &st) == 0) { rt_last_error = 183; return 0; }    /* ERROR_ALREADY_EXISTS */
    if (MKDIR(path) != 0) { rt_last_error = 3; return 0; }
    return 1;
}
IMP(RemoveDirectoryA) { char path[600]; map_path(IARG(c, 0), path, sizeof path); if (rmdir(path) != 0) { rt_last_error = 145; return 0; } return 1; }
IMP(DeleteFileA) { char path[600]; map_path(IARG(c, 0), path, sizeof path); if (remove(path) != 0) { rt_last_error = 2; return 0; } return 1; }
IMP(MoveFileA)
{
    char a[600], b[600]; map_path(IARG(c, 0), a, sizeof a); map_path(IARG(c, 1), b, sizeof b);
    struct stat st; if (stat(b, &st) == 0) { rt_last_error = 183; return 0; }       /* MoveFile never replaces */
    if (rename(a, b) != 0) { rt_last_error = 2; return 0; }
    return 1;
}
IMP(SetFileTime) { return fh_get(IARG(c, 0)) ? 1u : 0u; }                         /* accepted, timestamps are not changed */
IMP(CreateProcessA)
{
    char app[300] = "", cmd[300] = "";
    if (IARG(c, 0)) gstr(IARG(c, 0), app, sizeof app);
    if (IARG(c, 1)) gstr(IARG(c, 1), cmd, sizeof cmd);
    fprintf(stderr, "[CreateProcessA] '%s' '%s' -> refused (no processes on this platform)\n", app, cmd);
    rt_last_error = 2; return 0;
}
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)                  /* proleptic Gregorian, 1970-01-01 = 0 */
{
    y -= m <= 2; int64_t era = (y >= 0 ? y : y - 399) / 400; unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
IMP(SystemTimeToFileTime)
{
    uint32_t s = IARG(c, 0), d = IARG(c, 1);
    unsigned y = LD16(s), mo = LD16(s + 2), dd = LD16(s + 6), h = LD16(s + 8), mi = LD16(s + 10), se = LD16(s + 12), ms = LD16(s + 14);
    if (y < 1601 || mo < 1 || mo > 12 || dd < 1 || dd > 31 || h > 23 || mi > 59 || se > 59 || ms > 999) { rt_last_error = 87; return 0; }
    int64_t secs = days_from_civil(y, mo, dd) * 86400 + h * 3600 + mi * 60 + se;
    uint64_t v = (uint64_t)(secs * 10000000ll + (int64_t)ms * 10000ll) + 116444736000000000ull;
    ST32(d, (uint32_t)v); ST32(d + 4, (uint32_t)(v >> 32)); return 1;
}
IMP(LocalFileTimeToFileTime) { uint32_t s = IARG(c, 0), d = IARG(c, 1); ST32(d, LD32(s)); ST32(d + 4, LD32(s + 4)); return 1; }   /* local time == UTC, as in FileTimeToLocalFileTime */

/* ---------------- .ini files (GetPrivateProfileString / WritePrivateProfileString) ---------------- */
/* A file name without a path lives in the Windows directory on real Windows: map it to C:\WINDOWS. */
static void ini_path(uint32_t gfile, char* out, size_t n)
{
    char f[300]; gstr(gfile, f, sizeof f);
    if (!strchr(f, '\\') && !strchr(f, '/') && !strchr(f, ':')) snprintf(out, n, "%s/_win/c/WINDOWS/%s", g_root, f);
    else map_path(gfile, out, n);
}
static char* ini_load(const char* path, size_t* len)
{
    FILE* f = fopen(path, "rb"); if (!f) { *len = 0; char* e = malloc(1); e[0] = 0; return e; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char* b = malloc((size_t)n + 1); *len = fread(b, 1, (size_t)n, f); b[*len] = 0; fclose(f); return b;
}
static void trim(char* s) { size_t n = strlen(s); while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0; size_t i = 0; while (s[i] == ' ' || s[i] == '\t') ++i; if (i) memmove(s, s + i, strlen(s + i) + 1); }
/* Copies a string list (each entry NUL terminated, list ends with an extra NUL) truncated the Win32 way. */
static uint32_t put_list(uint32_t dst, uint32_t size, const char* list, size_t n)
{
    if (size == 0) return 0;
    if (size == 1) { ST8(dst, 0); return 0; }
    if (n + 1 <= size) { memcpy(g_mem + dst, list, n); ST8(dst + n, 0); return (uint32_t)(n ? n : 0); }
    memcpy(g_mem + dst, list, size - 2); ST8(dst + size - 2, 0); ST8(dst + size - 1, 0); return size - 2;
}
IMP(GetPrivateProfileStringA)   /* (app, key, default, out, size, file) */
{
    uint32_t gapp = IARG(c, 0), gkey = IARG(c, 1), gdef = IARG(c, 2), out = IARG(c, 3), size = IARG(c, 4);
    char path[600], app[256] = "", key[256] = "", def[1024] = "";
    ini_path(IARG(c, 5), path, sizeof path);
    if (gapp) gstr(gapp, app, sizeof app);
    if (gkey) gstr(gkey, key, sizeof key);
    if (gdef) { gstr(gdef, def, sizeof def); trim(def); }
    size_t len; char* text = ini_load(path, &len);
    char* list = malloc(len + 2); size_t ln = 0; int in_sec = 0, found = 0; char val[2048] = "";
    for (char* line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        char l[2048]; snprintf(l, sizeof l, "%s", line); trim(l);
        if (l[0] == '[') {
            char* e = strchr(l, ']'); if (e) *e = 0;
            char* nm = l + 1; trim(nm);
            if (!gapp) { size_t k = strlen(nm); memcpy(list + ln, nm, k + 1); ln += k + 1; }
            in_sec = gapp && !strcasecmp(nm, app);
            continue;
        }
        if (!in_sec || l[0] == ';' || !l[0]) continue;
        char* eq = strchr(l, '='); if (eq) *eq = 0;
        char k[1024]; snprintf(k, sizeof k, "%s", l); trim(k);
        if (!gkey) { size_t kn = strlen(k); memcpy(list + ln, k, kn + 1); ln += kn + 1; continue; }
        if (!found && eq && !strcasecmp(k, key)) {
            snprintf(val, sizeof val, "%s", eq + 1); trim(val);
            size_t vn = strlen(val); if (vn >= 2 && (val[0] == '"' || val[0] == '\'') && val[vn - 1] == val[0]) { val[vn - 1] = 0; memmove(val, val + 1, vn - 1); }
            found = 1;
        }
    }
    uint32_t r;
    if (!gapp || !gkey) r = put_list(out, size, list, ln);
    else {
        const char* s = found ? val : def; size_t n = strlen(s);
        if (size == 0) r = 0;
        else { if (n >= size) n = size - 1; memcpy(g_mem + out, s, n); ST8(out + n, 0); r = (uint32_t)n; }
        if (!found) rt_last_error = 2;
    }
    free(list); free(text);
    return r;
}
IMP(WritePrivateProfileStringA) /* (app, key, value, file): key NULL deletes the section, value NULL deletes the key */
{
    uint32_t gapp = IARG(c, 0), gkey = IARG(c, 1), gval = IARG(c, 2);
    if (!gapp) return 1;                                      /* NULL everything = flush the cache: nothing is cached */
    char path[600], app[256], key[256] = "", val[2048] = "";
    ini_path(IARG(c, 3), path, sizeof path);
    gstr(gapp, app, sizeof app);
    if (gkey) gstr(gkey, key, sizeof key);
    if (gval) gstr(gval, val, sizeof val);
    size_t len; char* text = ini_load(path, &len);
    size_t cap = len + strlen(app) + strlen(key) + strlen(val) + 16; char* out = malloc(cap); size_t on = 0;
#define APPEND(...) do { int k_ = snprintf(out + on, cap - on, __VA_ARGS__); if (k_ > 0) on += (size_t)k_; } while (0)
    int in_sec = 0, sec_seen = 0, done = 0;
    char* p = text;
    while (*p) {
        char* nl = strchr(p, '\n'); size_t raw = nl ? (size_t)(nl - p) : strlen(p);
        char l[2048]; size_t cp = raw < sizeof l - 1 ? raw : sizeof l - 1; memcpy(l, p, cp); l[cp] = 0; trim(l);
        int keep = 1;
        if (l[0] == '[') {
            if (in_sec && !done && gkey && gval) { APPEND("%s=%s\r\n", key, val); done = 1; }   /* append the new key at the end of its section */
            char nm[256]; snprintf(nm, sizeof nm, "%s", l + 1); char* e = strchr(nm, ']'); if (e) *e = 0; trim(nm);
            in_sec = !strcasecmp(nm, app); if (in_sec) sec_seen = 1;
            if (in_sec && !gkey) keep = 0;
        } else if (in_sec) {
            if (!gkey) keep = 0;
            else {
                char k[1024]; snprintf(k, sizeof k, "%s", l); char* eq = strchr(k, '=');
                if (eq) { *eq = 0; trim(k); if (!strcasecmp(k, key)) { keep = 0; if (gval && !done) { APPEND("%s=%s\r\n", key, val); done = 1; } } }
            }
        }
        if (keep) {
            if (on + raw + 2 >= cap) { cap = (on + raw + 2) * 2; out = realloc(out, cap); }
            memcpy(out + on, p, raw); on += raw; out[on++] = '\n';
        }
        p += raw + (nl ? 1 : 0);
    }
    if (gkey && gval && !done) {
        if (on + strlen(app) + strlen(key) + strlen(val) + 16 >= cap) { cap = on + strlen(app) + strlen(key) + strlen(val) + 64; out = realloc(out, cap); }
        if (!sec_seen) APPEND("[%s]\r\n", app);               /* otherwise the section was the last one in the file */
        APPEND("%s=%s\r\n", key, val);
    }
#undef APPEND
    mkdirs_for(path);
    FILE* f = fopen(path, "wb");
    uint32_t ok = 0;
    if (f) { fwrite(out, 1, on, f); fclose(f); ok = 1; } else rt_last_error = 5;
    free(out); free(text);
    return ok;
}

/* ---------------- registry: in memory, saved to <root>/_win/registry.txt ---------------- */
typedef struct { char key[256]; char name[128]; uint32_t type, size; uint8_t* data; } RegVal;
static RegVal* g_rv; static uint32_t g_nrv, g_caprv;
static char g_rkeys[256][256]; static uint32_t g_nrkeys;      /* keys that exist (created or loaded) */
static char g_rh[64][256]; static int g_rh_used[64];           /* open key handles -> full key path */
#define RH_BASE 0x00A00000u
static int g_reg_loaded;
static const char* reg_root_name(uint32_t h)
{
    switch (h) { case 0x80000000u: return "HKCR"; case 0x80000001u: return "HKCU"; case 0x80000002u: return "HKLM"; case 0x80000003u: return "HKU"; case 0x80000005u: return "HKCC"; default: return NULL; }
}
static int reg_key_exists(const char* k) { for (uint32_t i = 0; i < g_nrkeys; ++i) if (!strcasecmp(g_rkeys[i], k)) return 1; return 0; }
static void reg_add_key(const char* k)    /* adds the key and all its parents */
{
    char b[256]; snprintf(b, sizeof b, "%s", k);
    for (char* q = b;; ++q) {
        if (*q == '\\' || !*q) { char ch = *q; *q = 0; if (!reg_key_exists(b) && g_nrkeys < 256) snprintf(g_rkeys[g_nrkeys++], 256, "%s", b); *q = ch; }
        if (!*q) break;
    }
}
static void reg_path(char* reg_file, size_t n) { snprintf(reg_file, n, "%s/_win/registry.txt", g_root); }
static void reg_load(void)
{
    if (g_reg_loaded) return;
    g_reg_loaded = 1;
    char p[600]; reg_path(p, sizeof p); FILE* f = fopen(p, "rb"); if (!f) return;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line); while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        char* t1 = strchr(line, '\t'); if (!t1) { if (line[0]) reg_add_key(line); continue; }
        *t1 = 0; char* t2 = strchr(t1 + 1, '\t'); if (!t2) continue; *t2 = 0; char* t3 = strchr(t2 + 1, '\t'); if (!t3) continue; *t3 = 0;
        if (g_nrv == g_caprv) { g_caprv = g_caprv ? g_caprv * 2 : 32; g_rv = realloc(g_rv, g_caprv * sizeof *g_rv); }
        RegVal* v = &g_rv[g_nrv++]; snprintf(v->key, sizeof v->key, "%s", line); snprintf(v->name, sizeof v->name, "%s", t1 + 1);
        v->type = (uint32_t)strtoul(t2 + 1, NULL, 10); v->size = (uint32_t)(strlen(t3 + 1) / 2); v->data = malloc(v->size ? v->size : 1);
        for (uint32_t i = 0; i < v->size; ++i) { unsigned x; sscanf(t3 + 1 + 2 * i, "%2x", &x); v->data[i] = (uint8_t)x; }
        reg_add_key(line);
    }
    fclose(f);
}
static void reg_save(void)
{
    char p[600]; reg_path(p, sizeof p); mkdirs_for(p); FILE* f = fopen(p, "wb"); if (!f) return;
    for (uint32_t i = 0; i < g_nrkeys; ++i) fprintf(f, "%s\n", g_rkeys[i]);
    for (uint32_t i = 0; i < g_nrv; ++i) {
        fprintf(f, "%s\t%s\t%u\t", g_rv[i].key, g_rv[i].name, g_rv[i].type);
        for (uint32_t j = 0; j < g_rv[i].size; ++j) fprintf(f, "%02x", g_rv[i].data[j]);
        fputc('\n', f);
    }
    fclose(f);
}
/* full path of (hkey, subkey); 0 on a bad handle */
static int reg_full(uint32_t hk, uint32_t gsub, char* out, size_t n)
{
    const char* base = reg_root_name(hk);
    if (!base) { if (hk < RH_BASE || hk >= RH_BASE + 64u || !g_rh_used[hk - RH_BASE]) return 0; base = g_rh[hk - RH_BASE]; }
    char sub[256] = ""; if (gsub) gstr(gsub, sub, sizeof sub);
    char* s = sub; while (*s == '\\') ++s; size_t sl = strlen(s); while (sl && s[sl - 1] == '\\') s[--sl] = 0;
    if (*s) snprintf(out, n, "%s\\%s", base, s); else snprintf(out, n, "%s", base);
    return 1;
}
static uint32_t reg_open_handle(const char* full)
{
    for (uint32_t i = 0; i < 64; ++i) if (!g_rh_used[i]) { g_rh_used[i] = 1; snprintf(g_rh[i], 256, "%s", full); return RH_BASE + i; }
    return 0;
}
static RegVal* reg_find(const char* key, const char* name)
{
    for (uint32_t i = 0; i < g_nrv; ++i) if (!strcasecmp(g_rv[i].key, key) && !strcasecmp(g_rv[i].name, name)) return &g_rv[i];
    return NULL;
}
IMP(RegOpenKeyExA)      /* (hkey, subkey, options, sam, phk) */
{
    reg_load(); char full[256];
    if (!reg_full(IARG(c, 0), IARG(c, 1), full, sizeof full)) return 6;                   /* ERROR_INVALID_HANDLE */
    if (strchr(full, '\\') && !reg_key_exists(full)) return 2;                           /* ERROR_FILE_NOT_FOUND */
    uint32_t h = reg_open_handle(full); if (!h) return 8;
    ST32(IARG(c, 4), h); return 0;
}
IMP(RegCreateKeyExA)    /* (hkey, subkey, reserved, class, options, sam, security, phk, disposition) */
{
    reg_load(); char full[256];
    if (!reg_full(IARG(c, 0), IARG(c, 1), full, sizeof full)) return 6;
    int existed = reg_key_exists(full);
    if (!existed) { reg_add_key(full); reg_save(); }
    uint32_t h = reg_open_handle(full); if (!h) return 8;
    ST32(IARG(c, 7), h);
    if (IARG(c, 8)) ST32(IARG(c, 8), existed ? 2u : 1u);                                  /* REG_OPENED_EXISTING_KEY / REG_CREATED_NEW_KEY */
    return 0;
}
IMP(RegCloseKey) { uint32_t h = IARG(c, 0); if (h >= RH_BASE && h < RH_BASE + 64u) g_rh_used[h - RH_BASE] = 0; return 0; }
IMP(RegQueryValueExA)   /* (hkey, name, reserved, type*, data*, cb*) */
{
    reg_load(); char full[256], name[128] = "";
    if (!reg_full(IARG(c, 0), 0, full, sizeof full)) return 6;
    if (IARG(c, 1)) gstr(IARG(c, 1), name, sizeof name);
    RegVal* v = reg_find(full, name); if (!v) return 2;
    uint32_t pt = IARG(c, 3), pd = IARG(c, 4), pcb = IARG(c, 5);
    if (pt) ST32(pt, v->type);
    if (pd) {
        if (!pcb) return 87;
        if (LD32(pcb) < v->size) { ST32(pcb, v->size); return 234; }                    /* ERROR_MORE_DATA */
        memcpy(g_mem + pd, v->data, v->size);
    }
    if (pcb) ST32(pcb, v->size);
    return 0;
}
IMP(RegSetValueExA)     /* (hkey, name, reserved, type, data, cb) */
{
    reg_load(); char full[256], name[128] = "";
    if (!reg_full(IARG(c, 0), 0, full, sizeof full)) return 6;
    if (IARG(c, 1)) gstr(IARG(c, 1), name, sizeof name);
    uint32_t type = IARG(c, 3), pd = IARG(c, 4), cb = IARG(c, 5);
    if (cb > 1u << 20) return 87;
    RegVal* v = reg_find(full, name);
    if (!v) {
        if (g_nrv == g_caprv) { g_caprv = g_caprv ? g_caprv * 2 : 32; g_rv = realloc(g_rv, g_caprv * sizeof *g_rv); }
        v = &g_rv[g_nrv++]; memset(v, 0, sizeof *v); snprintf(v->key, sizeof v->key, "%s", full); snprintf(v->name, sizeof v->name, "%s", name);
    }
    free(v->data); v->type = type; v->size = cb; v->data = malloc(cb ? cb : 1); if (cb) memcpy(v->data, g_mem + pd, cb);
    reg_add_key(full); reg_save();
    return 0;
}
IMP(RegDeleteKeyA)      /* (hkey, subkey): fails if the key has subkeys, like on NT */
{
    reg_load(); char full[256];
    if (!reg_full(IARG(c, 0), IARG(c, 1), full, sizeof full)) return 6;
    if (!reg_key_exists(full)) return 2;
    size_t fl = strlen(full);
    for (uint32_t i = 0; i < g_nrkeys; ++i) if (!strncasecmp(g_rkeys[i], full, fl) && g_rkeys[i][fl] == '\\') return 5;   /* ERROR_ACCESS_DENIED */
    for (uint32_t i = 0; i < g_nrkeys; ++i) if (!strcasecmp(g_rkeys[i], full)) { memmove(g_rkeys[i], g_rkeys[g_nrkeys - 1], 256); --g_nrkeys; break; }
    for (uint32_t i = 0; i < g_nrv;) if (!strcasecmp(g_rv[i].key, full)) { free(g_rv[i].data); g_rv[i] = g_rv[--g_nrv]; } else ++i;
    reg_save();
    return 0;
}

#define E(name, pop) { "KERNEL32.dll", #name, imp_##name, pop }
#define A(name, pop) { "ADVAPI32.dll", #name, imp_##name, pop }
IMP(GetUserNameA) { uint32_t b = IARG(c, 0), n = IARG(c, 1); const char* s = "Player"; if (!n || LD32(n) < 7) { if (n) ST32(n, 7); rt_last_error = 122; return 0; } put_cstr(b, s); ST32(n, 7); return 1; }
const RtImpImpl rt_impls_files[] = {
    E(CreateFileA, 28), E(ReadFile, 20), E(WriteFile, 20), E(SetFilePointer, 16), E(GetFileSize, 8), E(SetEndOfFile, 4), E(FlushFileBuffers, 4),
    E(CloseHandle, 4), E(GetFileType, 4), E(SetStdHandle, 8), E(GetFileTime, 16),
    E(FindFirstFileA, 8), E(FindNextFileA, 8), E(FindClose, 4),
    E(GetCurrentDirectoryA, 8), E(SetCurrentDirectoryA, 4), E(GetFullPathNameA, 16), E(GetDriveTypeA, 4), E(GetDiskFreeSpaceA, 20),
    E(GetTempPathA, 8), E(GetTempFileNameA, 16), E(GetEnvironmentVariableA, 12), E(SetEnvironmentVariableA, 8),
    E(GetLocalTime, 4), E(GetSystemTime, 4), E(FileTimeToSystemTime, 8), E(FileTimeToLocalFileTime, 8), E(FileTimeToDosDateTime, 12), E(GetTimeZoneInformation, 4),


    E(OutputDebugStringA, 4), E(DebugBreak, 0), E(LocalFree, 4), E(FormatMessageA, 28), E(CompareStringA, 24), E(CompareStringW, 24),
    E(LoadLibraryA, 4), E(FreeLibrary, 4), E(GetProcAddress, 8), E(GetModuleHandleA, 4),
    E(FindResourceA, 12), E(LoadResource, 8), E(LockResource, 4), E(SizeofResource, 8),
    E(SetErrorMode, 4), E(OpenFile, 12), E(CreateDirectoryA, 8), E(RemoveDirectoryA, 4), E(DeleteFileA, 4), E(MoveFileA, 8), E(SetFileTime, 16),
    E(CreateProcessA, 40), E(SystemTimeToFileTime, 8), E(LocalFileTimeToFileTime, 8),
    E(GetPrivateProfileStringA, 24), E(WritePrivateProfileStringA, 16),
    A(GetUserNameA, 8), A(RegOpenKeyExA, 20), A(RegCreateKeyExA, 36), A(RegCloseKey, 4), A(RegQueryValueExA, 24), A(RegSetValueExA, 24), A(RegDeleteKeyA, 8),
};
const uint32_t rt_nimpls_files = sizeof rt_impls_files / sizeof rt_impls_files[0];
