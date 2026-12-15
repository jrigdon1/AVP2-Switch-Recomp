#!/usr/bin/env python3
"""Differential test: run corpus functions natively (32-bit) and as lifted C; compare results.
usage: difftest.py <O0|O1|O2|Os> [stage] [function ...]   stage: build | run (default: both)
Every child process runs under ulimit (memory/cpu/file size) so a runaway program cannot hurt the machine."""
import subprocess, sys, os, re, textwrap
HERE = os.path.dirname(os.path.abspath(__file__)); TESTS = os.path.dirname(HERE); ROOT = os.path.dirname(TESTS)
TOOL = os.environ.get('AVP2RECOMP', '/tmp/avp2recomp'); ITER = int(os.environ.get('ITER', '2000'))
variant = sys.argv[1]
stage = sys.argv[2] if len(sys.argv) > 2 and sys.argv[2] in ('build', 'run') else 'both'
only = set(a for a in sys.argv[2:] if a not in ('build', 'run'))
W = f'/tmp/dt_{variant}'; os.makedirs(W, exist_ok=True)

def sh(cmd, timeout=60, mem_kb=4_000_000, cpu_s=30):
    """run under ulimit; stdout goes to a file (capped at 20MB) so memory use is bounded"""
    out = f'{W}/.out'
    wrapped = f'ulimit -v {mem_kb}; ulimit -t {cpu_s}; ulimit -f 40000; ({cmd}) > {out} 2> {out}.err'
    try: p = subprocess.run(['bash', '-c', wrapped], timeout=timeout)
    except subprocess.TimeoutExpired:
        subprocess.run(['pkill', '-f', W], capture_output=True)
        class R: returncode = 124; stdout = ''; stderr = 'TIMEOUT: ' + cmd[:100]
        return R()
    class R: pass
    r = R(); r.returncode = p.returncode
    r.stdout = open(out, errors='replace').read(20_000_000); r.stderr = open(out + '.err', errors='replace').read(20000)
    return r

def seed_of(name):
    h = 2166136261
    for ch in name: h = ((h ^ ord(ch)) * 16777619) & 0xffffffff
    return h | 1

# name, arg kinds, result kind, call template ({0},{1},.. are the typed argument variables)
F = [
 ('sw_dense', ['i'], 'r32', 'sw_dense((int){0})'),
 ('sw_sparse',['i'], 'r32', 'sw_sparse((int){0})'),
 ('bits',     ['u'], 'r32', 'bits({0})'),
 ('tern',     ['i','i','i'], 'r32', 'tern((int){0},(int){1},(int){2})'),
 ('sel',      ['i'], 'r32', 'sel((int){0})'),
 ('manyargs', ['i','i','i','i','pos','i','pos','i'], 'r32', 'manyargs((int){0},(int){1},(int){2},(int){3},(int){4},(int){5},(int){6},(int){7})'),
 ('mul64',    ['ll','ll'], 'r64', 'mul64({0},{1})'),
 ('lsh',      ['ll','s'], 'r64', '(u64)lsh((long long){0},(int){1})'),
 ('cc',       ['c'], 'r8', 'cc((char){0})'),
 ('cmpx',     ['p0','n'], 'r32', 'cmpx((int*){0},(int){1})'),
 ('loopx',    ['p0','n'], 'void', 'loopx((int*){0},(int){1})'),
 ('gather',   ['p0','m','m'], 'r32', 'gather((int*){0},(int){1},(int){2})'),
 ('strl',     ['str'], 'r32', 'strl((const char*){0})'),
 ('sh',       ['p0','p1','p2'], 'r16', '(u32)sh((short*){0},(char*){1},(unsigned char*){2})'),
 ('copybig',  ['p0','p1'], 'void', 'copybig((void*){0},(const void*){1})'),
 ('clearbig', ['p0'], 'void', 'clearbig((void*){0})'),
 # ---- x87 ----
 ('fmath',    ['d','d','f'], 'f64', 'fmath({0},{1},{2})'),
 ('fconv',    ['i','u','ll'], 'f32', 'fconv((int){0},{1},(long long){2})'),
 ('fcmp',     ['d','d'], 'f64', 'fcmp({0},{1})'),
 ('fabsi',    ['d'], 'r32', 'fabsi({0})'),
 ('fsq',      ['d'], 'f64', 'fsq({0})'),
 ('fdotf',    ['pf0','pf1','n'], 'f32', 'fdotf((float*){0},(float*){1},(int){2})'),
 ('fpoly',    ['d'], 'f64', 'fpoly({0})'),
 ('ftrunc',   ['f'], 'r32', 'ftrunc({0})'),
 ('fround2',  ['d'], 'r32', 'fround2({0})'),
 ('fsubs',    ['d','d','d'], 'f64', 'fsubs({0},{1},{2})'),
 ('fmin3',    ['f','f','f'], 'f32', 'fmin3({0},{1},{2})'),
 ('fnegabs',  ['d'], 'f64', 'fnegabs({0})'),
 ('fsel',     ['d','d','i'], 'f64', 'fsel({0},{1},(int){2})'),
 ('f2ll',     ['d'], 'r64', '(u64)f2ll({0})'),
 ('i2f',      ['i','h'], 'f32', 'i2f((int){0},(short){1})'),
 ('fenvt',    ['d','p0'], 'r32', 'fenvt({0},(unsigned*){1})'),
]
PROTOS = '''int sw_dense(int); int sw_sparse(int); int bits(unsigned); int tern(int,int,int); int sel(int);
int manyargs(int,int,int,int,int,int,int,int); unsigned long long mul64(unsigned long long,unsigned long long);
long long lsh(long long,int); char cc(char); int cmpx(int*,int); void loopx(int*,int); int gather(int*,int,int);
int strl(const char*); short sh(short*,char*,unsigned char*); void copybig(void*,const void*); void clearbig(void*);
double fmath(double,double,float); float fconv(int,unsigned,long long); double fcmp(double,double); int fabsi(double); double fsq(double);
float fdotf(float*,float*,int); double fpoly(double); int ftrunc(float); int fround2(double); double fsubs(double,double,double);
float fmin3(float,float,float); double fnegabs(double); double fsel(double,double,int); long long f2ll(double); float i2f(int,short); unsigned fenvt(double,unsigned*);'''
GB = [0x00800000, 0x00801000, 0x00802000]

COMMON_TYPES = 'typedef unsigned int u32; typedef unsigned long long u64; typedef unsigned char u8;\n'
COMMON_BODY = r"""
static u32 rng_state = 0x12345678u;
static u32 rnd(void){ u32 x = rng_state; x ^= x << 13; x ^= x >> 17; x ^= x << 5; rng_state = x; return x; }
static u32 gen_any(void){ switch (rnd() & 7) { case 0: return 0; case 1: return 1; case 2: return 0xffffffffu; case 3: return 0x80000000u;
    case 4: return 0x7fffffffu; case 5: return rnd() & 0xff; case 6: return (u32)(int)(signed char)(rnd() & 0xff); default: return rnd(); } }
static u32 gen_small(u32 n){ return rnd() % n; }
static double gen_dbl(void){ double d = (double)(int)gen_any(); u32 k = gen_small(20); while (k--) d *= 0.5; return d; }
static void fill_bufs(void){ for (int i = 0; i < 3; ++i) { u32* b = buf(i); for (int j = 0; j < 64; ++j) b[j] = rnd(); } }
static void fix_string(void){ u8* b = (u8*)buf(0); for (int j = 0; j < 255; ++j) b[j] = (u8)(rnd() % 255 + 1); b[gen_small(200)] = 0; }
static void fix_floats(void){ for (int i = 0; i < 2; ++i) { u32* b = buf(i); for (int j = 0; j < 64; ++j) { float v = (float)((int)(b[j] >> 8) - 8388608) * 0.0009765625f; __builtin_memcpy(&b[j], &v, 4); } } }
static u32 chk(int i){ u32 h = 2166136261u; u8* b = (u8*)buf(i); for (int j = 0; j < 256; ++j) { h ^= b[j]; h *= 16777619u; } return h; }
"""

def body(f, mode, addr=None):
    name, kinds, rk, tmpl = f
    decl, words, toks = [], [], []
    for i, k in enumerate(kinds):
        simple = {'i':'gen_any()','u':'gen_any()','c':'gen_any() & 0xff','h':'gen_any() & 0xffff','n':'gen_small(17)','m':'gen_small(4)','s':'gen_small(64)','pos':'gen_small(255) + 1'}
        ptrs = {'p0':0,'p1':1,'p2':2,'pf0':0,'pf1':1,'str':0}
        if k in simple:
            decl.append(f'u32 a{i} = {simple[k]};'); toks.append(f'a{i}')
            words.append({'c':f'(u32)(int)(signed char)a{i}','h':f'(u32)(int)(short)a{i}'}.get(k, f'a{i}'))
        elif k in ptrs:
            e = ('(u32)B[%d]' % ptrs[k]) if mode == 'native' else hex(GB[ptrs[k]])
            decl.append(f'u32 a{i} = {e};'); toks.append(f'a{i}'); words.append(f'a{i}')
        elif k == 'd':
            decl.append(f'double d{i} = gen_dbl(); u32 a{i}_0, a{i}_1; {{ u64 t; __builtin_memcpy(&t, &d{i}, 8); a{i}_0 = (u32)t; a{i}_1 = (u32)(t >> 32); }}')
            toks.append(f'd{i}'); words += [f'a{i}_0', f'a{i}_1']
        elif k == 'f':
            decl.append(f'float f{i} = (float)gen_dbl(); u32 a{i}; __builtin_memcpy(&a{i}, &f{i}, 4);')
            toks.append(f'f{i}'); words.append(f'a{i}')
        elif k == 'll':
            decl.append(f'u32 a{i}_0 = gen_any(); u32 a{i}_1 = gen_any(); u64 l{i} = ((u64)a{i}_1 << 32) | a{i}_0;')
            toks.append(f'l{i}'); words += [f'a{i}_0', f'a{i}_1']
        else: raise Exception(k)
    fixf = any(k.startswith('pf') for k in kinds)
    s = ['rng_state = 0x%08xu;' % seed_of(name), 'for (int it = 0; it < %d; ++it) {' % ITER,
         '  fill_bufs();' + (' fix_string();' if 'str' in kinds else '') + (' fix_floats();' if fixf else '')]
    s += ['  ' + d for d in decl]
    call = tmpl.format(*toks)
    nanfix64 = 'u64 t; __builtin_memcpy(&t, &r, 8); if (r != r) t = 0x7ff8000000000000ull; u32 lo = (u32)t, hi = (u32)(t >> 32);'
    nanfix32 = 'u32 t; __builtin_memcpy(&t, &r, 4); if (r != r) t = 0x7fc00000u; u32 lo = t, hi = 0;'
    if mode == 'native':
        if rk == 'r64': s.append(f'  u64 r = {call}; u32 lo = (u32)r, hi = (u32)(r >> 32);')
        elif rk == 'void': s.append(f'  {call}; u32 lo = 0, hi = 0;')
        elif rk == 'r8': s.append(f'  u32 lo = (u32)(u8){call}, hi = 0;')
        elif rk == 'r16': s.append(f'  u32 lo = (u32)(unsigned short){call}, hi = 0;')
        elif rk == 'f64': s.append(f'  double r = {call}; {nanfix64}')
        elif rk == 'f32': s.append(f'  float r = {call}; {nanfix32}')
        else: s.append(f'  u32 lo = (u32){call}, hi = 0;')
    else:
        fp = rk in ('f64', 'f32')
        s.append('  u32 w[] = {%s}; u32 hi = 0; u32 lo = call_guest(0x%08x, %d, w, &hi, %d);' % (', '.join(words), addr, len(words), 7 if fp else 0))
        if rk == 'r8': s.append('  lo &= 0xff; hi = 0;')
        elif rk == 'r16': s.append('  lo &= 0xffff; hi = 0;')
        elif rk == 'r32': s.append('  hi = 0;')
        elif rk == 'void': s.append('  lo = 0; hi = 0;')
        elif rk == 'f64': s.append(f'  {{ double r = cpu.fp[cpu.top]; {nanfix64} (void)lo; (void)hi; report("{name}", lo, hi, chk(0), chk(1), chk(2)); continue; }}')
        elif rk == 'f32': s.append(f'  {{ float r = (float)cpu.fp[cpu.top]; {nanfix32} (void)lo; (void)hi; report("{name}", lo, hi, chk(0), chk(1), chk(2)); continue; }}')
    s += [f'  report("{name}", lo, hi, chk(0), chk(1), chk(2));', '}']
    return '\n'.join(s)

def select(): return [f for f in F if (not only or f[0] in only)]

flags = {'O0':'-O0','O1':'-O1','O2':'-O2','Os':'-Os'}[variant]
cc32 = '-m32 -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables -fno-pic -mno-sse -mno-mmx -mfpmath=387 -fno-math-errno'
obj = f'{W}/corpus.o'

if stage in ('build', 'both'):
    r = sh(f'gcc {cc32} -c {flags} -o {obj} {TESTS}/corpus.c'); assert r.returncode == 0, r.stderr
    und = sh(f'nm -u {obj}').stdout.split()
    if und: print('note: corpus references external symbols:', und)
    r = sh(f'python3 {TESTS}/mkpe.py {obj} {W}/c.exe'); assert r.returncode == 0, r.stderr
    sys_helpers = textwrap.dedent('''
        static long sys_write(const char* s, u32 n){ long r; __asm__ volatile("int $0x80" : "=a"(r) : "0"(4), "b"(1), "c"(s), "d"(n) : "memory"); return r; }
        static void sys_exit(int c){ long r; __asm__ volatile("int $0x80" : "=a"(r) : "0"(1), "b"(c) : "memory"); for (;;); }
        static char obuf[1 << 20]; static u32 olen;
        static void flush_out(void){ u32 off = 0; while (off < olen) { long r = sys_write(obuf + off, olen - off); if (r <= 0) break; off += (u32)r; } olen = 0; }
        static void oput(const char* s, u32 n){ if (olen + n > sizeof obuf) flush_out(); for (u32 i = 0; i < n; ++i) obuf[olen++] = s[i]; }
        static u32 B[3][64];
        static u32* buf(int i){ return B[i]; }
        static void put8(u32 v){ char b[9]; for (int i = 7; i >= 0; --i) { b[i] = "0123456789abcdef"[v & 15]; v >>= 4; } oput(" ", 1); oput(b, 8); }
        static void report(const char* n, u32 a, u32 b, u32 c0, u32 c1, u32 c2){ u32 l = 0; while (n[l]) ++l; oput(n, l);
            put8(a); put8(b); put8(c0); put8(c1); put8(c2); oput("\\n", 1); }
    ''')
    code = COMMON_TYPES + sys_helpers + COMMON_BODY + PROTOS + '\nvoid _start(void){\n { unsigned short cw = 0x27F; __asm__ volatile("fldcw %0" :: "m"(cw)); }\n' + '\n'.join(body(f, 'native') for f in select()) + '\n flush_out(); sys_exit(0);\n}\n'
    open(f'{W}/native.c', 'w').write(code)
    r = sh(f'gcc {cc32} -O1 -nostdlib -c -o {W}/native.o {W}/native.c'); assert r.returncode == 0, r.stderr[:2000]
    r = sh(f'ld -m elf_i386 -e _start --unresolved-symbols=ignore-all -o {W}/native {W}/native.o {obj}'); assert r.returncode == 0, r.stderr
    r = sh([TOOL, f'{W}/c.exe', '--csv', f'{W}/c.exe.csv', '--cfg', '--lift', f'{W}/lift'][0] + f' {W}/c.exe --csv {W}/c.exe.csv --cfg --lift {W}/lift')
    assert r.returncode == 0, r.stdout + r.stderr
    m = re.search(r'unsupported insns\s+:\s+(\d+)', r.stdout); open(f'{W}/unsup.txt', 'w').write(m.group(1) if m else '?')
    syms = {l.split(',')[0]: int(l.split(',')[1], 16) for l in open(f'{W}/c.exe.csv').read().split()}
    lcode = '#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <sys/mman.h>\n#include "rt.h"\n' + COMMON_TYPES
    lcode += 'static u32* buf(int i);\n' + COMMON_BODY
    lcode += r"""
static u32* buf(int i){ static const u32 g[3] = {0x00800000u, 0x00801000u, 0x00802000u}; return (u32*)(g_mem + g[i]); }
static CPU cpu;
static void report(const char* n, u32 a, u32 b, u32 c0, u32 c1, u32 c2){ printf("%s %08x %08x %08x %08x %08x\n", n, a, b, c0, c1, c2); }
static u32 call_guest(u32 addr, int n, const u32* w, u32* edx, u32 want_top){
    rt_cpu_init(&cpu);
    u32 sp = 0x00a00000u; for (int i = n - 1; i >= 0; --i) { sp -= 4; ST32(sp, w[i]); }
    sp -= 4; ST32(sp, 0xdeadbeefu); cpu.r[4] = sp; u32 want = sp + 4;
    rt_call(&cpu, addr);
    if (cpu.r[4] != want) { fprintf(stderr, "ESP mismatch after call: %08x vs %08x\n", cpu.r[4], want); exit(3); }
    if (cpu.top != want_top) { fprintf(stderr, "FPU stack imbalance after call: top=%u expected %u\n", cpu.top, want_top); exit(4); }
    *edx = cpu.r[2]; return cpu.r[0];
}
static uint8_t raw[1 << 22];
static void load_pe(const char* path){
    FILE* f = fopen(path, "rb"); if (!f) { perror(path); exit(2); }
    size_t n = fread(raw, 1, sizeof raw, f); fclose(f); (void)n;
    uint32_t pe = *(uint32_t*)(raw + 0x3c), base = *(uint32_t*)(raw + pe + 24 + 28), nsec = *(uint16_t*)(raw + pe + 6), opt = *(uint16_t*)(raw + pe + 20);
    uint32_t hdrs = *(uint32_t*)(raw + pe + 24 + 60); memcpy(g_mem + base, raw, hdrs);
    for (uint32_t i = 0; i < nsec; ++i) { uint8_t* s = raw + pe + 24 + opt + i * 40;
        uint32_t va = *(uint32_t*)(s + 12), rs = *(uint32_t*)(s + 16), ro = *(uint32_t*)(s + 20); memcpy(g_mem + base + va, raw + ro, rs); }
}
int main(int argc, char** argv){
    if (argc < 3) return 2;
    g_mem = mmap(NULL, (size_t)64 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_mem == MAP_FAILED) { perror("mmap"); return 2; }
    load_pe(argv[1]);
    const char* want = argv[2];
"""
    for f in F:   # always generate all functions so the lifted binary is built once
        lcode += '    if (!strcmp(want, "%s")) {\n%s\n    }\n' % (f[0], body(f, 'lift', syms[f[0]]))
    lcode += '    return 0;\n}\n'
    open(f'{W}/lift_main.c', 'w').write(lcode)
    srcs = ' '.join(sorted(os.path.join(f'{W}/lift', x) for x in os.listdir(f'{W}/lift') if x.endswith('.c')))
    r = sh(f'gcc -std=gnu11 -O1 -w -I{ROOT}/runtime -I{W}/lift -o {W}/lifted {W}/lift_main.c {srcs} {ROOT}/runtime/rt.c -lm', timeout=120, cpu_s=100)
    if r.returncode != 0: print(r.stderr[:3000]); sys.exit(1)
    print(f'[{variant}] build ok')

if stage in ('run', 'both'):
    unsup = open(f'{W}/unsup.txt').read()
    r = sh(f'{W}/native | head -c 8000000', timeout=60, cpu_s=40, mem_kb=500_000)
    nout = r.stdout
    nat = {}
    for l in nout.splitlines(): nat.setdefault(l.split()[0], []).append(l)
    print(f'[{variant}] unsupported instructions lifted as traps: {unsup}; native produced {len(nout.splitlines())} result lines')
    bad = 0
    for f in select():
        name = f[0]
        p = sh(f'{W}/lifted {W}/c.exe {name} | head -c 8000000', timeout=60, cpu_s=40, mem_kb=500_000)
        got = p.stdout.splitlines(); exp = nat.get(name, [])
        if p.returncode != 0 or p.stderr.strip():
            last = p.stderr.strip().splitlines()[-1] if p.stderr.strip() else ''
            print(f'  {name:10s} PROBLEM rc={p.returncode}, {len(got)}/{len(exp)} results before stopping: {last}'); bad += 1; continue
        mism = [i for i in range(min(len(got), len(exp))) if got[i] != exp[i]]
        if len(got) != len(exp) or mism:
            i = mism[0] if mism else min(len(got), len(exp))
            print(f'  {name:10s} MISMATCH {len(mism)}/{len(exp)}; first at iter {i}:\n      native: {exp[i] if i < len(exp) else None}\n      lifted: {got[i] if i < len(got) else None}'); bad += 1
        else: print(f'  {name:10s} ok ({len(exp)} calls)')
    print(f'[{variant}] ' + ('ALL MATCH' if bad == 0 else f'{bad} function(s) differ'))
    sys.exit(1 if bad else 0)
