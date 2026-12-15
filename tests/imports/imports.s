.intel_syntax noprefix
.text
.globl t_ver, t_cmdlen, t_heap, t_tibchain, t_tibstack, t_qpf, t_tls, t_wc, t_missing, t_file, t_find, t_disk, t_wsprintf1, t_wsprintf2, t_dll, t_bt_outer, t_bt_inner
t_ver:      call dword ptr [0x405400]
            ret
t_cmdlen:   call dword ptr [0x405404]
            push eax
            call dword ptr [0x405408]
            ret
t_heap:     push 0x100000
            push 0x1000
            push 0
            call dword ptr [0x40540c]
            mov esi, eax
            push 100
            push 8
            push esi
            call dword ptr [0x405410]
            mov edi, eax
            mov dword ptr [edi], 0x12345678
            mov ebx, [edi+4]
            add ebx, [edi]
            push edi
            push 0
            push esi
            call dword ptr [0x405414]
            mov eax, ebx
            ret
t_tibchain: mov eax, dword ptr fs:[0]
            ret
t_tibstack: mov eax, dword ptr fs:[4]
            sub eax, dword ptr fs:[8]
            ret
t_qpf:      sub esp, 8
            lea eax, [esp]
            push eax
            call dword ptr [0x405418]
            mov eax, [esp]
            add esp, 8
            ret
t_tls:      call dword ptr [0x40541c]
            mov esi, eax
            push 0x1234
            push esi
            call dword ptr [0x405420]
            push esi
            call dword ptr [0x405424]
            ret
t_wc:       sub esp, 16
            mov ebx, esp
            push 0
            push 0
            push 16
            push ebx
            push -1
            push offset wstr
            push 0
            push 0
            call dword ptr [0x405428]
            movzx ecx, byte ptr [ebx]
            movzx edx, byte ptr [ebx+1]
            shl eax, 16
            shl ecx, 8
            or eax, ecx
            or eax, edx
            add esp, 16
            ret
t_missing:  call dword ptr [0x40542c]
            ret
t_file:     sub esp, 64
            mov ebx, esp
            push 0
            push 0x80
            push 2
            push 0
            push 0
            push 0x40000000
            push offset fname
            call dword ptr [0x405430]
            mov esi, eax
            push 0
            lea eax, [ebx+32]
            push eax
            push 8
            push offset fdata
            push esi
            call dword ptr [0x405434]
            push esi
            call dword ptr [0x405444]
            push 0
            push 0x80
            push 3
            push 0
            push 0
            push 0x80000000
            push offset fname
            call dword ptr [0x405430]
            mov esi, eax
            push 0
            push 0
            push 2
            push esi
            call dword ptr [0x40543c]
            push 0
            lea eax, [ebx+32]
            push eax
            push 3
            lea eax, [ebx]
            push eax
            push esi
            call dword ptr [0x405438]
            push 0
            push esi
            call dword ptr [0x405440]
            mov edi, eax
            push esi
            call dword ptr [0x405444]
            movzx eax, byte ptr [ebx]
            shl eax, 8
            movzx ecx, byte ptr [ebx+1]
            or eax, ecx
            shl eax, 8
            movzx ecx, byte ptr [ebx+2]
            or eax, ecx
            shl edi, 24
            or eax, edi
            add esp, 64
            ret
t_find:     sub esp, 352
            mov ebx, esp
            push ebx
            push offset pat
            call dword ptr [0x40544c]
            mov esi, eax
            xor edi, edi
            cmp esi, -1
            je 1f
            mov edi, 1
1:          push ebx
            push esi
            call dword ptr [0x405450]
            shl edi, 8
            or edi, eax
            push ebx
            push esi
            call dword ptr [0x405450]
            shl edi, 8
            or edi, eax
            push esi
            call dword ptr [0x405454]
            mov eax, edi
            add esp, 352
            ret
t_disk:     sub esp, 16
            mov ebx, esp
            lea eax, [ebx+12]
            push eax
            lea eax, [ebx+8]
            push eax
            lea eax, [ebx+4]
            push eax
            push ebx
            push 0
            call dword ptr [0x405448]
            mov eax, [ebx+4]
            mov ecx, [ebx]
            shl ecx, 16
            or eax, ecx
            add esp, 16
            ret
t_wsprintf1: sub esp, 64
            mov ebx, esp
            push 255
            push offset s_hi
            push 1234
            push offset fmt1
            push ebx
            call dword ptr [0x405480]
            add esp, 20
            movzx ecx, byte ptr [ebx+2]
            movzx edx, byte ptr [ebx+3]
            shl eax, 16
            shl ecx, 8
            or eax, ecx
            or eax, edx
            add esp, 64
            ret
t_wsprintf2: sub esp, 64
            mov ebx, esp
            push 0xBEEF
            push 0x5A
            push offset s_ab
            push -42
            push offset fmt2
            push ebx
            call dword ptr [0x405480]
            add esp, 24
            movzx ecx, byte ptr [ebx+2]
            movzx edx, byte ptr [ebx+11]
            shl eax, 16
            shl ecx, 8
            or eax, ecx
            or eax, edx
            add esp, 64
            ret
t_dll:      sub esp, 96
            mov ebx, esp
            push offset dllname
            call dword ptr [0x405458]
            mov esi, eax
            push 64
            lea eax, [ebx]
            push eax
            push 17
            push esi
            call dword ptr [0x405484]
            mov edi, eax
            push 0
            push 64
            lea eax, [ebx+32]
            push eax
            push 0
            push 0x1001
            push esi
            push 0xA00
            call dword ptr [0x40545c]
            shl edi, 24
            shl eax, 16
            or edi, eax
            movzx ecx, byte ptr [ebx]
            shl ecx, 8
            or edi, ecx
            movzx ecx, byte ptr [ebx+32]
            or edi, ecx
            mov eax, edi
            add esp, 96
            ret
t_bt_outer: push ebp
            mov ebp, esp
            call t_bt_inner
            pop ebp
            ret
t_bt_inner: push 0
            push offset s_cap
            push offset s_txt
            push 0
            call dword ptr [0x405488]
            ret
.section .rodata
s_cap: .asciz "Cap"
s_txt: .asciz "Text"
dllname: .asciz "res.dll"
wstr: .short 0x48, 0x69, 0
fname: .asciz "t.bin"
fdata: .ascii "ABCDEFGH"
pat: .asciz "a*.txt"
fmt1: .asciz "n=%d %s %x"
fmt2: .asciz "%5d|%-4s|%c|%08X"
s_hi: .asciz "hi"
s_ab: .asciz "ab"
