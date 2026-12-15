#!/usr/bin/env python3
import subprocess, os, sys
H = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(H)); W = '/tmp/imptest'; os.makedirs(W, exist_ok=True)
TOOL = os.environ.get('AVP2RECOMP', '/tmp/avp2recomp')
def run(cmd, **kw): return subprocess.run(cmd, shell=True, capture_output=True, text=True, timeout=120, **kw)
imps = ['KERNEL32.dll!' + n for n in ['GetVersion','GetCommandLineA','lstrlenA','HeapCreate','HeapAlloc','HeapFree','QueryPerformanceFrequency','TlsAlloc','TlsSetValue','TlsGetValue','WideCharToMultiByte','GetThreadLocale','CreateFileA','WriteFile','ReadFile','SetFilePointer','GetFileSize','CloseHandle','GetDiskFreeSpaceA','FindFirstFileA','FindNextFileA','FindClose','LoadLibraryA','FormatMessageA']] + ['USER32.dll!wsprintfA','USER32.dll!LoadStringA','USER32.dll!MessageBoxA']
r = run(f'as --32 -o {W}/t.o {H}/imports.s'); assert r.returncode == 0, r.stderr
r = run(f'python3 {H}/mkpe_imp.py {W}/t.o {W}/t.exe ' + ' '.join(imps)); assert r.returncode == 0, r.stderr
r = run(f'{TOOL} {W}/t.exe --csv {W}/t.exe.csv --cfg --lift {W}/lift'); assert r.returncode == 0, r.stdout + r.stderr
unsup = [l for l in r.stdout.splitlines() if 'unsupported insns' in l]; print(unsup[0].strip())
srcs = ' '.join(f'{W}/lift/{f}' for f in sorted(os.listdir(f'{W}/lift')) if f.endswith('.c'))
r = run(f'gcc -std=c11 -O1 -w -I{ROOT}/runtime -I{W}/lift -o {W}/imptest {H}/run_imports_test.c {srcs} {ROOT}/runtime/rt.c {ROOT}/runtime/rt_env.c {ROOT}/runtime/rt_imports.c {ROOT}/runtime/rt_bind.c {ROOT}/runtime/rt_files.c {ROOT}/runtime/rt_win.c -lm'); assert r.returncode == 0, r.stderr[:3000]
syms = {l.split(',')[0]: l.split(',')[1].strip() for l in open(f'{W}/t.exe.csv')}
import shutil
shutil.rmtree(f'{W}/root', ignore_errors=True); os.makedirs(f'{W}/root')
run(f'python3 {H}/mkdll.py {W}/root/res.dll')
for n in ('a1.txt', 'a2.txt', 'b1.txt'): open(f'{W}/root/{n}', 'w').write('x')
expect = {'t_dll': 0x05044842, 't_file': 0x08434445, 't_find': 0x00010100, 't_disk': 0x00080200, 't_wsprintf1': 0x000C3132, 't_wsprintf2': 0x00152D5A, 't_ver': 0x0A280105, 't_cmdlen': 12, 't_heap': 0x12345678, 't_tibchain': 0xFFFFFFFF, 't_tibstack': 0x800000, 't_qpf': 1000000, 't_tls': 0x1234, 't_wc': 0x00034869}
bad = 0
for name, want in expect.items():
    r = run(f'{W}/imptest {W}/t.exe {W}/root {name}:{syms[name]}')
    got = r.stdout.split()
    ok = r.returncode == 0 and len(got) >= 2 and int(got[1], 16) == want and 'ESP-MISMATCH' not in r.stdout
    print(f'  {name:11s} {"ok" if ok else "FAIL"}  got={r.stdout.strip() or r.stderr.strip()[-120:]}  want={want:08x}'); bad += not ok
r = run(f'{W}/imptest {W}/t.exe {W}/root t_missing:{syms["t_missing"]}')
ok = r.returncode != 0 and 'MISSING IMPORT called: KERNEL32.dll!GetThreadLocale' in r.stderr
print(f'  t_missing   {"ok" if ok else "FAIL"}  (unimplemented import aborts by name: {[l for l in r.stderr.splitlines() if "MISSING" in l]})'); bad += not ok
r = run(f'{W}/imptest {W}/t.exe {W}/root t_bt_outer:{syms["t_bt_outer"]}')
ok = '[MessageBox] Cap: Text' in r.stderr and 't_bt_inner' in r.stderr and 't_bt_outer' in r.stderr and 'recent imports' in r.stderr and 'USER32.dll!MessageBoxA' in r.stderr
print(f'  t_bt        {"ok" if ok else "FAIL"}  (message box prints a named call stack and the recent imports)'); bad += not ok
if not ok: print(r.stderr)
r = run(f'{W}/imptest {W}/t.exe {W}/root t_ver:{syms["t_ver"]}')
print(r.stderr.strip().splitlines()[0] if r.stderr.strip() else '')
print('ALL OK' if not bad else f'{bad} FAILED'); sys.exit(1 if bad else 0)
