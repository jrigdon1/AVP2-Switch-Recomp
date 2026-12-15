#!/usr/bin/env python3
"""Write a minimal resource-only DLL (like LithTech's ltmsg.dll): RT_STRING block 2 (id 17 = "Hello") and RT_MESSAGETABLE (ids 0x1000 "Alpha", 0x1001 "Beta")."""
import struct, sys
out = sys.argv[1]
def dirhdr(nnamed, nid): return struct.pack('<IIHHHH', 0, 0, 0, 0, nnamed, nid)
RS = 0x1000
sdata = struct.pack('<H', 0) + struct.pack('<H', 5) + 'Hello'.encode('utf-16-le') + struct.pack('<H', 0) * 14
def entry(txt):
    b = txt.encode() + b'\0'; b += b'\0' * ((-len(b)) % 4)
    return struct.pack('<HH', 4 + len(b), 0) + b
e1, e2 = entry('Alpha'), entry('Beta')
mdata = struct.pack('<I', 1) + struct.pack('<III', 0x1000, 0x1001, 16) + e1 + e2
rsrc = bytearray(0x200)
def put(off, b): rsrc[off:off + len(b)] = b
put(0x00, dirhdr(0, 2) + struct.pack('<II', 6, 0x80000000 | 0x30) + struct.pack('<II', 11, 0x80000000 | 0x60))
put(0x30, dirhdr(0, 1) + struct.pack('<II', 2, 0x80000000 | 0x48))       # string block id 2 -> language dir
put(0x48, dirhdr(0, 1) + struct.pack('<II', 0x409, 0x90))
put(0x60, dirhdr(0, 1) + struct.pack('<II', 1, 0x80000000 | 0x78))       # message table name 1
put(0x78, dirhdr(0, 1) + struct.pack('<II', 0x409, 0xA0))
put(0x90, struct.pack('<IIII', RS + 0xC0, len(sdata), 0, 0))
put(0xA0, struct.pack('<IIII', RS + 0x100, len(mdata), 0, 0))
put(0xC0, sdata); put(0x100, mdata)
dos = bytearray(0x40); dos[0:2] = b'MZ'; struct.pack_into('<I', dos, 0x3C, 0x40)
opt = bytearray(224); struct.pack_into('<H', opt, 0, 0x10B); struct.pack_into('<I', opt, 28, 0x10000000); struct.pack_into('<I', opt, 32, 0x1000)
struct.pack_into('<I', opt, 36, 0x200); struct.pack_into('<I', opt, 56, 0x2000); struct.pack_into('<I', opt, 60, 0x200); struct.pack_into('<I', opt, 92, 16)
struct.pack_into('<II', opt, 96 + 2 * 8, RS, 0x200)
hdr = bytes(dos) + b'PE\0\0' + struct.pack('<HHIIIHH', 0x14C, 1, 0, 0, 0, 224, 0x2102) + bytes(opt)
hdr += struct.pack('<8sIIIIIIHHI', b'.rsrc', 0x200, RS, 0x200, 0x200, 0, 0, 0, 0, 0x40000040)
open(out, 'wb').write(hdr + b'\0' * (0x200 - len(hdr)) + bytes(rsrc))
