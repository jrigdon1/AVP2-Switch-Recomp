# Link an ELF .o at fixed addresses and wrap .text/.rodata into a PE32 (+ seed CSV from the symbol table).
import subprocess, struct, sys, re
obj, out = sys.argv[1], sys.argv[2]
subprocess.run(['ld','-m','elf_i386','-r' if False else '-e','0','--unresolved-symbols=ignore-all','-Ttext=0x401000','--section-start=.rodata=0x404000','-o','/tmp/lnk.elf',obj],check=True)
subprocess.run(['objcopy','-O','binary','-j','.text','/tmp/lnk.elf','/tmp/t.bin'],check=True)
rod = subprocess.run(['objcopy','-O','binary','-j','.rodata','/tmp/lnk.elf','/tmp/r.bin'],capture_output=True)
text=open('/tmp/t.bin','rb').read(); rdata=open('/tmp/r.bin','rb').read() if rod.returncode==0 else b''
def al(b,n): return b+b'\0'*((-len(b))%n)
tp=al(text,0x200); rp=al(rdata or b'\0',0x200)
base=0x400000; tva=0x1000; rva_=0x4000
hdrs=0x200
dos=bytearray(0x40); dos[0:2]=b'MZ'; struct.pack_into('<I',dos,0x3C,0x40)
opt=bytearray(224); struct.pack_into('<H',opt,0,0x10B); struct.pack_into('<I',opt,16,tva); struct.pack_into('<I',opt,28,base)
struct.pack_into('<I',opt,56,rva_+((len(rp)+0xFFF)&~0xFFF)); struct.pack_into('<I',opt,60,hdrs); struct.pack_into('<I',opt,92,16)
def sec(n,vs,va,rs,ro,ch): return struct.pack('<8sIIIIIIHHI',n,vs,va,rs,ro,0,0,0,0,ch)
hdr=bytes(dos)+b'PE\0\0'+struct.pack('<HHIIIHH',0x14C,2,0,0,0,224,0x102)+bytes(opt)
hdr+=sec(b'.text',len(text),tva,len(tp),hdrs,0x60000020)+sec(b'.rdata',max(len(rdata),1),rva_,len(rp),hdrs+len(tp),0x40000040)
open(out,'wb').write(al(hdr,hdrs)+tp+rp)
nm=subprocess.run(['nm','--defined-only','-n','/tmp/lnk.elf'],capture_output=True,text=True).stdout
with open(out+'.csv','w') as f:
    for l in nm.splitlines():
        a,t,n=l.split()
        if t in 'Tt': f.write(f'{n},0x{int(a,16):08x}\n')
