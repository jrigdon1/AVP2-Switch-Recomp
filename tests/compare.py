import re, subprocess, sys
def objdump(path):
    out = subprocess.run(['objdump','-d','-j','.text','-M','intel','--insn-width=16',path],capture_output=True,text=True).stdout
    rows = {}  # addr -> (len, mnemonic, operand)
    for line in out.splitlines():
        m = re.match(r'^\s*([0-9a-f]+):\t((?:[0-9a-f]{2} )+)\s*\t?(.*)$', line)
        if not m: continue
        addr=int(m.group(1),16); n=len(m.group(2).split()); txt=m.group(3).strip()
        rows[addr]=(n,txt)
    return rows
def mine(path):
    subprocess.run(['objcopy','-O','binary','-j','.text',path,'/tmp/text.bin'],check=True)
    r = subprocess.run(['./sweep_raw','/tmp/text.bin'],capture_output=True,text=True).stdout
    rows={}
    for l in r.splitlines():
        p=l.split()
        rows[int(p[0],16)] = ('BAD',) if p[1]=='BAD' else (int(p[1]),int(p[2]),int(p[3],16))
    return rows
tot=bad=tbad=0
for path in sys.argv[1:]:
    o=objdump(path); m=mine(path); fb=ft=0; n=0
    for a,(ln,txt) in sorted(o.items()):
        n+=1
        mm=m.get(a)
        if mm is None or mm[0]=='BAD' or mm[0]!=ln:
            fb+=1
            if fb<=8: print(f'  LEN MISMATCH {path} {a:x}: objdump={ln} [{txt}] mine={mm}')
            continue
        mn=txt.split()[0] if txt else ''
        if (mn.startswith('j') and mn!='jmp' or mn=='jmp') and re.match(r'^[a-z]+\s+[0-9a-f]+\s',txt+' '):
            tgt=int(txt.split()[1],16)
            if mm[2]!=tgt:
                ft+=1
                if ft<=8: print(f'  TARGET MISMATCH {path} {a:x}: [{txt}] mine={mm[2]:x}')
    extra=[a for a in m if a not in o and m[a][0]!='BAD']
    print(f'{path}: {n} insns, length mismatches {fb}, target mismatches {ft}, desync-extra {len(extra)}')
    tot+=n; bad+=fb; tbad+=ft
print(f'TOTAL {tot} insns, {bad} length mismatches, {tbad} target mismatches')
