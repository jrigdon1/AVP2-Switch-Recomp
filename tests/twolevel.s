.intel_syntax noprefix
.text
.globl sw2, sw3
sw2:                       # VC6-style two-level switch: byte index table -> dword jump table
    mov eax, [esp+4]
    dec eax
    cmp eax, 10
    ja  def2
    movzx ecx, byte ptr [eax+idxtab]
    jmp dword ptr [ecx*4+jtab]
c0: mov eax, 100
    ret
c1: mov eax, 200
    ret
c2: mov eax, 300
    ret
def2: xor eax, eax
    ret
sw3:                       # plain dense switch, guard is `cmp/jae` form (count = N)
    mov ecx, [esp+4]
    cmp ecx, 3
    jae def3
    jmp dword ptr [ecx*4+jt3]
d0: mov eax, 1
    ret
d1: mov eax, 2
    ret
d2: mov eax, 3
    ret
def3: xor eax, eax
    ret
.section .rodata
idxtab: .byte 0,1,2,0,1,2,0,1,2,0,1
.align 4
jtab:   .long c0, c1, c2
jt3:    .long d0, d1, d2
