.intel_syntax noprefix
.text
.globl sw4, withseh
sw4:                        # VC6: xor ecx,ecx ; mov cl,[eax+idx] ; jmp [ecx*4+tab]
    mov eax, [esp+4]
    add eax, -5
    cmp eax, 6
    ja  def4
    xor ecx, ecx
    mov cl, byte ptr [eax+idx4]
    jmp dword ptr [ecx*4+tab4]
case_a: mov eax, 10
    ret
case_b: mov eax, 20
    ret
def4: xor eax, eax
    ret
    .align 16, 0xCC
withseh:                    # push offset stub: stub is only reachable through this immediate
    push ebp
    mov ebp, esp
    push -1
    push offset ehstub
    mov eax, fs:[0]
    push eax
    pop eax
    pop ebp
    ret
    .align 16, 0xCC
ehstub:                     # 2-instruction EH stub, like VC6's __ehhandler$ thunks
    mov eax, 0x404100
    jmp ehcommon
    .align 16, 0xCC
ehcommon:
    ret
.section .rodata
idx4: .byte 0,1,0,1,1,0,1
.align 4
tab4: .long case_a, case_b
