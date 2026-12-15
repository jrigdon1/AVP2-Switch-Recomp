// Switch runner (the counterpart of runtime/run_host.c): the game files live in sdmc:/avp2 (the user copies their own
// AVP2 folder there: lithtech.exe, d3d.ren, the .REZ files, autoexec.cfg, _win/ ...), the log goes to
// sdmc:/avp2/avp2_log.txt, and the recompiled program runs on a thread with a large stack.
// Optional sdmc:/avp2/switch_args.txt: lines NAME=VALUE set environment variables (AVP2_KEYS, AVP2_FRAMES, AVP2_SHOT,
// AVP2_DDRAW_LOG ...); lines naming a .rez archive load it as a
// mod (rt_mods.c); any other line is added to the guest command line.
#include <switch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <unistd.h>
#include <stdalign.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "rt.h"
#include "rt_mods.h"
#include "rt_game.h"

#define ROOT GAME_DIR
#ifndef APP_VERSION
#define APP_VERSION "?"
#endif
int rt_switch_init(void);

static char g_cmd[4096];
static int g_exit;

static void add_arg(const char* a)
{
    size_t n = strlen(g_cmd);
    snprintf(g_cmd + n, sizeof g_cmd - n, strchr(a, ' ') ? " \"%s\"" : " %s", a);
}
/* autoexec.cfg (the engine rewrites it on every exit) must enable the DirectInput keyboard and bind the mouse axes, or the
   game reads neither: the engine only reads bound device objects, and cshell binds the profile's keys only once the keyboard
   device exists. Copies of the PC folder can lack both (it happened here), so add whatever is missing. */
static void fix_autoexec(void)
{
    FILE* f = fopen(ROOT "/autoexec.cfg", "rb"); if (!f) return;
    static char buf[1 << 16]; size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f);
    int kb = strstr(buf, "\"##keyboard\"") != NULL, ax = strstr(buf, "\"##x-axis\"") != NULL, ay = strstr(buf, "\"##y-axis\"") != NULL;
    int lf = strstr(buf, "\"LockOnFlip\"") != NULL;   /* d3d.ren locks the back buffer after every frame to wait for the GPU: off */
    if (kb && ax && ay && lf) return;
    f = fopen(ROOT "/autoexec.cfg", "ab"); if (!f) return;
    if (n && buf[n - 1] != '\n') fputs("\n", f);
    if (!kb) {
        static const struct { int dik; const char* act; } b[] = { { 17, "Forward" }, { 31, "Backward" }, { 30, "StrafeLeft" }, { 32, "StrafeRight" },
            { 57, "Jump" }, { 47, "NextVision" }, { 28, "Message" }, { 15, "ScoreDisplay" }, { 58, "Run" }, { 203, "Left" }, { 205, "Right" } };
        fputs("enabledevice \"##keyboard\"\n", f);
        for (size_t i = 0; i < sizeof b / sizeof b[0]; ++i) fprintf(f, "rangebind \"##keyboard\" \"##%d\" 0.000000 0.000000 \"%s\" \n", b[i].dik, b[i].act);
    }
    if (!ax) fputs("rangebind \"##mouse\" \"##x-axis\" 0.000000 0.000000 \"Axis1\" \n", f);
    if (!ay) fputs("rangebind \"##mouse\" \"##y-axis\" 0.000000 0.000000 \"Axis2\" \n", f);
    if (!lf) fputs("\"LockOnFlip\" \"0\"\n", f);
    fclose(f);
    fprintf(stderr, "autoexec.cfg: added%s%s%s%s\n", kb ? "" : " keyboard bindings", ax ? "" : " mouse x-axis", ay ? "" : " mouse y-axis", lf ? "" : " LockOnFlip 0");
}
/* Profiles/*.txt: a binding with no key, mouse or joystick (Name = " @ @ ") is filled from Profiles/Default.prf, the game's
   defaults. The user's profile had lost every Marine key this way (saved while the engine had no keyboard device). */
static const char* prf_value(const char* def, const char* sect, const char* key, size_t klen, size_t* vlen)
{
    char hdr[64]; snprintf(hdr, sizeof hdr, "[%s]", sect);
    const char* p = strstr(def, hdr); if (!p) return NULL;
    const char* end = strstr(p + 1, "\n["); if (!end) end = p + strlen(p);
    for (const char* l = strchr(p, '\n'); l && l < end; l = strchr(l + 1, '\n')) {
        const char* q = l + 1;
        if (!strncmp(q, key, klen) && (q[klen] == ' ' || q[klen] == '\t' || q[klen] == '=')) {
            const char* v = strchr(q, '='); const char* e = strpbrk(q, "\r\n"); if (!v || (e && v > e)) return NULL;
            ++v; while (*v == ' ' || *v == '\t') ++v;
            *vlen = e ? (size_t)(e - v) : strlen(v); return v;
        }
    }
    return NULL;
}
static void fix_profiles(void)
{
    static char def[1 << 16], in[1 << 16], out[1 << 17];
    FILE* f = fopen(ROOT "/Profiles/Default.prf", "rb"); if (!f) return;
    size_t dn = fread(def, 1, sizeof def - 1, f); def[dn] = 0; fclose(f);
    DIR* d = opendir(ROOT "/Profiles"); if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        size_t nl = strlen(e->d_name);
        if (nl < 5 || strcasecmp(e->d_name + nl - 4, ".txt")) continue;
        char path[512]; snprintf(path, sizeof path, ROOT "/Profiles/%s", e->d_name);
        if (!(f = fopen(path, "rb"))) continue;
        size_t n = fread(in, 1, sizeof in - 1, f); in[n] = 0; fclose(f);
        size_t on = 0; int fixed = 0; char sect[64] = "";
        for (char* l = in; *l; ) {
            char* eol = strchr(l, '\n'); size_t ll = eol ? (size_t)(eol - l + 1) : strlen(l);
            if (l[0] == '[') { char* r = memchr(l, ']', ll); if (r && r - l - 1 < (long)sizeof sect) { memcpy(sect, l + 1, (size_t)(r - l - 1)); sect[r - l - 1] = 0; } }
            char* eq = memchr(l, '=', ll); const char* v = NULL; size_t vlen = 0;
            if (eq && sect[0] && strstr(eq, "\" @ @ \"") && strstr(eq, "\" @ @ \"") < l + ll) {
                size_t kl = strcspn(l, " \t=");
                v = prf_value(def, sect, l, kl, &vlen);
                if (v && !(vlen >= 7 && !strncmp(v, "\" @ @ \"", 7))) {
                    size_t pre = (size_t)(eq - l + 1);
                    memcpy(out + on, l, pre); on += pre; out[on++] = ' ';
                    memcpy(out + on, v, vlen); on += vlen;
                    if (l[ll - 2] == '\r') out[on++] = '\r';
                    if (eol) out[on++] = '\n';
                    fprintf(stderr, "profile %s [%s]: %.*s = %.*s (from Default.prf)\n", e->d_name, sect, (int)kl, l, (int)vlen, v);
                    ++fixed; l += ll; continue;
                }
            }
            memcpy(out + on, l, ll); on += ll; l += ll;
        }
        if (fixed && (f = fopen(path, "wb"))) { fwrite(out, 1, on, f); fclose(f); }
    }
    closedir(d);
}
void rt_prof_register(int index); void rt_prof_start(void); void rt_prof_stop(void);
extern void (*rt_thread_on_start)(int index);
static void* guest_main(void* p)
{
    (void)p;
    rt_prof_register(0);                                 /* the guest main thread (index 0) runs here */
    rt_thread_on_start = rt_prof_register;
    rt_prof_start();
    if (rt_env_init()) { g_exit = 1; return NULL; }
    uint32_t entry = 0;
    if (rt_load_pe(ROOT "/lithtech.exe", &entry)) { fprintf(stderr, "cannot load " ROOT "/lithtech.exe\n"); g_exit = 1; return NULL; }
    rt_bind_imports();
    static CPU cpu;
    rt_cpu_init(&cpu);
    rt_thread_init(&cpu);
    cpu.r[4] -= 4; ST32(cpu.r[4], 0xdeadc0deu);                  /* return address for the entry function */
    fprintf(stderr, "starting at guest entry 0x%08x\n", entry);
    rt_call(&cpu, entry);
    fprintf(stderr, "guest entry returned, eax=0x%08x\n", cpu.r[0]);
    g_exit = (int)cpu.r[0];
    return NULL;
}

/* ---------------- the log ----------------
   Each line used to be an SD card request on the game's thread (~20 ms on hardware, several lines every 100 frames). stderr now fills a ring in
   memory and a thread on core 2 writes it out. The ring is emptied before exit, abort (linked with --wrap=abort) and on a crash. */
#define LOGN (1u << 18)
static char g_lring[LOGN]; static volatile uint32_t g_lhead, g_ltail;     /* free-running positions */
static Mutex g_lmx; static CondVar g_lcv; static Thread g_lth; static int g_lfd = -1;
static void log_put(const char* p, uint32_t n)
{
    while (n) {
        mutexLock(&g_lmx);
        uint32_t room = LOGN - (g_lhead - g_ltail), k = n < room ? n : room;
        for (uint32_t i = 0; i < k; ++i) g_lring[(g_lhead + i) & (LOGN - 1)] = p[i];
        g_lhead += k; p += k; n -= k;
        condvarWakeOne(&g_lcv); mutexUnlock(&g_lmx);
        if (n) svcSleepThread(1000000);
    }
}
static _ssize_t log_write(struct _reent* r, void* ck, const char* p, size_t n) { (void)r; (void)ck; log_put(p, (uint32_t)n); return (_ssize_t)n; }
static void log_thread(void* a)
{
    (void)a;
    for (;;) {
        mutexLock(&g_lmx);
        while (g_lhead == g_ltail) condvarWait(&g_lcv, &g_lmx);
        uint32_t t = g_ltail & (LOGN - 1), n = g_lhead - g_ltail;
        mutexUnlock(&g_lmx);
        if (n > LOGN - t) n = LOGN - t;
        for (uint32_t k = 0, bad = 0; k < n && bad < 20;) { ssize_t w = write(g_lfd, g_lring + t + k, n - k); if (w > 0) k += (uint32_t)w; else { ++bad; svcSleepThread(5000000); } }
        {   static uint64_t last; uint64_t now = armTicksToNs(armGetSystemTick());     /* on the card for good: a crash of the whole console loses at most this */
            if (now - last > 2000000000ull) { last = now; fsync(g_lfd); } }
        mutexLock(&g_lmx); g_ltail += n; mutexUnlock(&g_lmx);
    }
}
static void log_drain(void) { for (int i = 0; i < 2000 && g_lhead != g_ltail; ++i) svcSleepThread(1000000); fsync(g_lfd); }
static void log_start(void)
{
    g_lfd = fileno(stderr);
    if (R_FAILED(threadCreate(&g_lth, log_thread, NULL, NULL, 0x8000, 0x2C, 2))) return;       /* then stderr stays as it is */
    if (R_FAILED(threadStart(&g_lth))) { threadClose(&g_lth); return; }
    fflush(stderr); stderr->_write = (void*)log_write;
    atexit(log_drain);
}
void __real_abort(void) __attribute__((noreturn));
void __wrap_abort(void) { fflush(stderr); log_drain(); __real_abort(); }
extern char _start[];
alignas(16) uint8_t __nx_exception_stack[0x4000]; uint64_t __nx_exception_stack_size = sizeof __nx_exception_stack;
void __libnx_exception_handler(ThreadExceptionDump* x)      /* a crash: note where (offsets = addresses in avp2.elf), save the log, then let the system report it */
{
    char b[200]; uint64_t s = (uint64_t)(uintptr_t)_start;
    int n = snprintf(b, sizeof b, "\n[crash] error 0x%x at pc 0x%llx, called from 0x%llx, address 0x%llx\n", x->error_desc,
                     (unsigned long long)(x->pc.x - s), (unsigned long long)(x->lr.x - s), (unsigned long long)x->far.x);
    if (n > 0) log_put(b, (uint32_t)n < sizeof b ? (uint32_t)n : (uint32_t)sizeof b - 1);
    log_drain();
}

/* ---------------- are the game files where they should be? ----------------
   Runs before anything else is started. If not, the reason goes on the screen (and into <game>_log.txt), instead of the app just closing. */
static int is_file(const char* p) { struct stat st; return stat(p, &st) == 0 && !S_ISDIR(st.st_mode); }
static uint32_t pe_stamp(const char* path)
{
    FILE* f = fopen(path, "rb"); if (!f) return 0;
    uint32_t o = 0, t = 0; fseek(f, 60, SEEK_SET); fread(&o, 4, 1, f); fseek(f, (long)o + 8, SEEK_SET); fread(&t, 4, 1, f); fclose(f); return t;
}
static int find_game(const char* dir, int depth, char* out, size_t n)     /* a folder with this game's lithtech.exe */
{
    char p[600]; snprintf(p, sizeof p, "%s/lithtech.exe", dir);
    if (is_file(p) && pe_stamp(p) == GAME_STAMP) { snprintf(out, n, "%s", dir); return 1; }
    if (!depth) return 0;
    DIR* d = opendir(dir); if (!d) return 0;
    struct dirent* e; int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || !strcasecmp(e->d_name, "Nintendo") || !strcasecmp(e->d_name, "atmosphere") || !strcasecmp(e->d_name, "emuMMC")) continue;
        struct stat st; snprintf(p, sizeof p, "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", e->d_name);
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) found = find_game(p, depth - 1, out, n);
    }
    closedir(d); return found;
}
static char g_why[3000];
static void why(const char* fmt, ...) { size_t n = strlen(g_why); va_list v; va_start(v, fmt); vsnprintf(g_why + n, sizeof g_why - n, fmt, v); va_end(v); }
static int files_ok(void)
{
    struct stat st; char at[512] = "";
    int have = stat(ROOT, &st) == 0 && S_ISDIR(st.st_mode); uint32_t stamp = pe_stamp(ROOT "/lithtech.exe");
    if (stamp != GAME_STAMP) {
        if (!have) why("There is no folder \"" GAME_FILE "\" in the main folder of the SD card.\n\n");
        else if (!is_file(ROOT "/lithtech.exe")) why("The folder \"" GAME_FILE "\" on the SD card has no lithtech.exe in it.\n\n");
        else why("The lithtech.exe in the folder \"" GAME_FILE "\" is not the one this app was made\nfrom (" GAME_TITLE " " GAME_VERSION "). Is it from the other game, or another version?\n\n");
        if (find_game(ROOT, 2, at, sizeof at) || find_game("sdmc:/", 2, at, sizeof at))
            why("The right files were found here:\n  %s\nMove everything inside that folder to:\n  " ROOT "\n", at);
        else why("Copy everything inside your installed " GAME_TITLE " folder\nto this folder on the SD card:\n  " ROOT "\n");
        return 0;
    }
    static const char* need[] = { "d3d.ren", "ltmsg.dll", GAME_NEED }; int miss = 0;
    for (size_t i = 0; i < sizeof need / sizeof need[0]; ++i) {
        char p[300]; snprintf(p, sizeof p, ROOT "/%s", need[i]); if (is_file(p)) continue;
        if (!miss++) why("These files are missing from " ROOT ":\n"); why("  %s\n", need[i]);
    }
#ifdef GAME_SHARED
    static const char* sh[] = { "AVP2.REZ", "SOUNDS.REZ", "ALIEN.REZ", "MARINE.REZ", "PREDATOR.REZ" }; int ms = 0;
    for (size_t i = 0; i < sizeof sh / sizeof sh[0]; ++i) {
        char p[300], q[300]; snprintf(p, sizeof p, ROOT "/%s", sh[i]); snprintf(q, sizeof q, GAME_SHARED "/%s", sh[i]); if (is_file(p) || is_file(q)) continue;
        if (!ms++) why("%s" GAME_TITLE " also needs these files of Aliens vs Predator 2.\nThey should be in " GAME_SHARED ":\n", miss ? "\n" : ""); why("  %s\n", sh[i]);
    }
    miss += ms;
#endif
    return !miss;
}
static void say_why(void)
{
    mkdir(ROOT, 0777);
    FILE* f = fopen(ROOT "/" GAME_FILE "_log.txt", "w");
    if (f) { fprintf(f, GAME_FILE ".nro " APP_VERSION " built " __DATE__ " " __TIME__ "\nnot started:\n%s", g_why); fclose(f); }
    consoleInit(NULL);
    printf("\n" GAME_TITLE " cannot start\n\n%s\n\nPress + to close.\n", g_why);
    PadState pad; padConfigureInput(8, HidNpadStyleSet_NpadStandard); padInitializeAny(&pad);
    while (appletMainLoop()) { padUpdate(&pad); if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break; consoleUpdate(NULL); }
    consoleExit(NULL);
}
/* the engine only opens a message box when it gives up: show it */
extern void (*rt_on_message)(const char* text);
static void show_message(const char* text)
{
    ErrorApplicationConfig c; fflush(stderr); log_drain();
    AppletType at = appletGetAppletType(); if (at != AppletType_Application && at != AppletType_SystemApplication) return;   /* elsewhere the system would stop the app with a fatal error */
    if (R_SUCCEEDED(errorApplicationCreate(&c, GAME_TITLE " had to stop. Select Details to see why.", text))) errorApplicationShow(&c);
}

int main(int argc, char** argv)
{
    (void)argc; (void)argv;
    if (!files_ok()) { say_why(); return 0; }
    romfsInit();
    rt_on_message = show_message;
    freopen(ROOT "/" GAME_FILE "_log.txt", "w", stderr); setvbuf(stderr, NULL, _IOLBF, 1u << 16); log_start();
    freopen(ROOT "/" GAME_FILE "_out.txt", "w", stdout);
    rt_set_game_root(ROOT);
#ifdef GAME_SHARED
    rt_set_game_shared(GAME_SHARED);
#endif
    fix_autoexec();
    fix_profiles();
    fprintf(stderr, GAME_FILE ".nro " APP_VERSION " built " __DATE__ " " __TIME__ " (L3+R3 = frame capture)\n");
    fprintf(stderr, "game root: " ROOT "\n");
    snprintf(g_cmd, sizeof g_cmd, "lithtech.exe");
    static const char* rez[] = { GAME_REZ };
    for (size_t i = 0; i < sizeof rez / sizeof rez[0]; ++i) { add_arg("-rez"); add_arg(rez[i]); }
    {   static const char* res[] = { "+ScreenWidth", "1280", "+ScreenHeight", "720", "+GameScreenWidth", "1280", "+GameScreenHeight", "720" };
        for (size_t i = 0; i < sizeof res / sizeof res[0]; ++i) add_arg(res[i]); }   /* 720p (console variables override autoexec.cfg) */
    {   FILE* f = fopen(ROOT "/switch_args.txt", "r"); char line[1024];
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0] || line[0] == '#') continue;
            if (rt_mods_line(line, add_arg)) continue;      /* mod archives */
            char* eq = strchr(line, '=');
            if (eq && eq > line && !strchr(line, ' ')) { *eq = 0; setenv(line, eq + 1, 1); fprintf(stderr, "env %s=%s\n", line, eq + 1); }
            else add_arg(line);
        }
        if (f) fclose(f);
    }
    rt_set_command_line(g_cmd);
    fprintf(stderr, "command line: %s\n", g_cmd);
    if (!rt_switch_init()) { fprintf(stderr, "graphics init failed\n"); fflush(stderr); romfsExit(); return 1; }

    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 64u << 20);
    if (pthread_create(&t, &a, guest_main, NULL) != 0) { fprintf(stderr, "cannot start the guest thread\n"); return 1; }
    pthread_join(t, NULL);
    rt_prof_stop();
    rt_net_exit();
    fprintf(stderr, "exit %d\n", g_exit); fflush(stderr);
    romfsExit();
    return g_exit;
}
