.intel_syntax noprefix
.text
.globl mc
mc: mov ecx, [esp+4]       # VC6 memcpy "LeadUp" dispatch: index in 1..3, table biased by -4
    mov eax, ecx
    sub ecx, 4
    jb  done
    and eax, 3
    add ecx, eax
    jmp dword ptr [eax*4+tabb-4]
l1: mov eax, 1
    ret
l2: mov eax, 2
    ret
l3: mov eax, 3
    ret
done: xor eax, eax
    ret
    .align 4
tabb: .long l1, l2, l3
