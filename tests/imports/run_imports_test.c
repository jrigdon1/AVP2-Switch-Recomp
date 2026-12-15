#include "rt.h"
int main(int argc, char** argv)
{
    if (argc < 4) return 2;
    rt_set_game_root(argv[2]);
    if (rt_env_init()) return 1;
    uint32_t entry; if (rt_load_pe(argv[1], &entry)) return 1;
    rt_bind_imports();
    static CPU cpu;
    for (int i = 3; i < argc; ++i) {
        char* name = argv[i]; char* colon = strchr(name, ':'); if (!colon) return 2; *colon = 0;
        uint32_t addr = (uint32_t)strtoul(colon + 1, 0, 16);
        rt_cpu_init(&cpu); rt_thread_init(&cpu);
        cpu.r[4] -= 4; ST32(cpu.r[4], 0xdeadc0deu); uint32_t want = cpu.r[4] + 4;
        rt_call(&cpu, addr);
        printf("%s %08x%s\n", name, cpu.r[0], cpu.r[4] == want ? "" : " ESP-MISMATCH"); fflush(stdout);
    }
    return 0;
}
