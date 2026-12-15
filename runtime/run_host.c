// Host runner: load the original exe, bind imports, and run the recompiled program from its entry point.
//   avp2_host <path-to-lithtech.exe> [guest args...]
// Missing Win32 imports abort with their name, which tells us what to implement next.
#include "rt.h"
#include "rt_mods.h"
#include "rt_game.h"
#include <signal.h>

static void on_crash(int sig) { fprintf(stderr, "\nhost signal %d (crash in lifted code or runtime)\n", sig); fflush(stderr); _Exit(128 + sig); }

static char g_cmd[4096];
static void add_arg(const char* a) { size_t n = strlen(g_cmd); snprintf(g_cmd + n, sizeof g_cmd - n, strchr(a, ' ') ? " \"%s\"" : " %s", a); }

int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s <lithtech.exe>\n", argv[0]); return 2; }
    if (getenv("AVP2_TRACE")) setvbuf(stderr, NULL, _IOFBF, 1u << 20);   /* unbuffered stderr makes tracing ~100x slower */
    signal(SIGSEGV, on_crash); signal(SIGILL, on_crash); signal(SIGFPE, on_crash);
    {   /* the game directory is where the exe lives; guest paths like C:\\avp2\\x map to <dir>/x */
        char dir[512]; snprintf(dir, sizeof dir, "%s", argv[1]);
        char* s1 = strrchr(dir, '/'); char* s2 = strrchr(dir, '\\'); char* sl = s1 > s2 ? s1 : s2;
        if (sl) *sl = 0; else strcpy(dir, ".");
        rt_set_game_root(dir);
        if (getenv("AVP2_SHARED")) rt_set_game_shared(getenv("AVP2_SHARED"));      /* a second folder to find .rez archives in */
        fprintf(stderr, "game root: %s\n", dir);
    }
    {   /* guest command line: extra host args, or by default the AVP2 resource list (the launcher's job) */
        char* cmd = g_cmd; const size_t cmdn = sizeof g_cmd;
        snprintf(cmd, cmdn, "lithtech.exe");
        if (argc > 2) {
            for (int i = 2; i < argc; ++i) {
                size_t n = strlen(cmd);
                snprintf(cmd + n, cmdn - n, strchr(argv[i], ' ') ? " \"%s\"" : " %s", argv[i]);
            }
        } else {
            static const char* rez[] = { GAME_REZ };
            for (size_t i = 0; i < sizeof rez / sizeof rez[0]; ++i) {
                size_t n = strlen(cmd);
                snprintf(cmd + n, cmdn - n, " -rez %s", rez[i]);
            }
        }
        if (getenv("AVP2_MODS")) rt_mods_line(getenv("AVP2_MODS"), add_arg);      /* extra archives, as in switch_args.txt */
        {   /* AVP2_RES=WxH (e.g. 1280x720 for the Switch): console variables on the command line override autoexec.cfg */
            const char* e = getenv("AVP2_RES"); unsigned w, h;
            if (e && sscanf(e, "%ux%u", &w, &h) == 2 && w >= 320 && h >= 200) {
                size_t n = strlen(cmd);
                snprintf(cmd + n, cmdn - n, " +ScreenWidth %u +ScreenHeight %u +GameScreenWidth %u +GameScreenHeight %u", w, h, w, h);
            }
        }
        rt_set_command_line(cmd);
        fprintf(stderr, "command line: %s\n", cmd);
    }
    if (rt_env_init()) return 1;
    uint32_t entry = 0;
    if (rt_load_pe(argv[1], &entry)) return 1;
    rt_bind_imports();
    static CPU cpu;
    rt_cpu_init(&cpu);
    rt_thread_init(&cpu);
    cpu.r[4] -= 4; ST32(cpu.r[4], 0xdeadc0deu);                  /* return address for the entry function */
    fprintf(stderr, "starting at guest entry 0x%08x\n", entry);
    rt_call(&cpu, entry);
    fprintf(stderr, "guest entry returned, eax=0x%08x\n", cpu.r[0]);
    return (int)cpu.r[0];
}
