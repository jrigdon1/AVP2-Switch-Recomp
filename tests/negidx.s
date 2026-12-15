.intel_syntax noprefix
.text
.globl md
md: mov ecx, [esp+4]
    and ecx, 7
    neg ecx                     # index in -7..0, table ENDS at the displacement (memmove CopyUnwindDown style)
    jmp dword ptr [ecx*4+tend]
    .align 4
t0: .long e7, e6, e5, e4, e3, e2, e1
tend: .long e0
e0: mov eax, 0
    ret
e1: mov eax, 1
    ret
e2: mov eax, 2
    ret
e3: mov eax, 3
    ret
e4: mov eax, 4
    ret
e5: mov eax, 5
    ret
e6: mov eax, 6
    ret
e7: mov eax, 7
    ret
