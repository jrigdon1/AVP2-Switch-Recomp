#!/usr/bin/env python3
"""Link an ELF .o at fixed addresses and wrap it in a PE32 with a real import table (all from one DLL).
usage: mkpe_imp.py obj out.exe DLL!Func [DLL!Func ...]   IAT slots: DLL d (in order of first appearance) at VA 0x405400 + 0x80*d + 4*index."""
import subprocess, struct, sys
obj, out, imps = sys.argv[1], sys.argv[2], sys.argv[3:]
subprocess.run(['ld', '-m', 'elf_i386', '-e', '0', '--unresolved-symbols=ignore-all', '-Ttext=0x401000', '--section-start=.rodata=0x404000', '-o', '/tmp/imp_lnk.elf', obj], check=True)
subprocess.run(['objcopy', '-O', 'binary', '-j', '.text', '/tmp/imp_lnk.elf', '/tmp/imp_t.bin'], check=True)
r = subprocess.run(['objcopy', '-O', 'binary', '-j', '.rodata', '/tmp/imp_lnk.elf', '/tmp/imp_r.bin'], capture_output=True)
text = open('/tmp/imp_t.bin', 'rb').read(); rdata = open('/tmp/imp_r.bin', 'rb').read() if r.returncode == 0 else b'\0'
def al(b, n): return b + b'\0' * ((-len(b)) % n)
dlls = []
for im in imps:
    d = im.split('!')[0]
    if d not in dlls: dlls.append(d)
assert len(dlls) <= 3
idata = bytearray(0x800)
off = 0x600
for d, dll in enumerate(dlls):
    struct.pack_into('<IIIII', idata, 20 * d, 0x5100 + 0x80 * d, 0, 0, 0x5500 + 0x20 * d, 0x5400 + 0x80 * d)
    idata[0x500 + 0x20 * d:0x500 + 0x20 * d + len(dll) + 1] = dll.encode() + b'\0'
    k = 0
    for im in imps:
        if im.split('!')[0] != dll: continue
        name = im.split('!')[1]
        struct.pack_into('<I', idata, 0x100 + 0x80 * d + 4 * k, 0x5000 + off); struct.pack_into('<I', idata, 0x400 + 0x80 * d + 4 * k, 0x5000 + off)
        idata[off + 2:off + 2 + len(name) + 1] = name.encode() + b'\0'
        off += (2 + len(name) + 1 + 1) & ~1; k += 1
tp, rp = al(text, 0x200), al(rdata, 0x200)
dos = bytearray(0x40); dos[0:2] = b'MZ'; struct.pack_into('<I', dos, 0x3C, 0x40)
opt = bytearray(224); struct.pack_into('<H', opt, 0, 0x10B); struct.pack_into('<I', opt, 16, 0x1000); struct.pack_into('<I', opt, 28, 0x400000)
struct.pack_into('<I', opt, 56, 0x6000); struct.pack_into('<I', opt, 60, 0x200); struct.pack_into('<I', opt, 92, 16); struct.pack_into('<II', opt, 96 + 8, 0x5000, 0x28)
sec = lambda n, vs, va, rs, ro, ch: struct.pack('<8sIIIIIIHHI', n, vs, va, rs, ro, 0, 0, 0, 0, ch)
hdr = bytes(dos) + b'PE\0\0' + struct.pack('<HHIIIHH', 0x14C, 3, 0, 0, 0, 224, 0x102) + bytes(opt)
hdr += sec(b'.text', len(text), 0x1000, len(tp), 0x200, 0x60000020) + sec(b'.rdata', len(rdata), 0x4000, len(rp), 0x200 + len(tp), 0x40000040) + sec(b'.idata', 0x800, 0x5000, 0x800, 0x200 + len(tp) + len(rp), 0xC0000040)
open(out, 'wb').write(al(hdr, 0x200) + tp + rp + bytes(idata))
import re
nm = subprocess.run(['nm', '--defined-only', '-n', '/tmp/imp_lnk.elf'], capture_output=True, text=True).stdout
with open(out + '.csv', 'w') as f:
    for l in nm.splitlines():
        a, t, n = l.split()
        if t in 'Tt': f.write(f'{n},0x{int(a, 16):08x}\n')
