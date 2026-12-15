.intel_syntax noprefix
.text
.globl fa, helper
fa:      mov eax, 1
         jmp thunk1                 # forward jmp to an unknown address: absorbed into fa's body
helper:  mov eax, 7
         ret
         .align 16, 0xcc
thunk1:  call helper
         jmp thunk2
         .align 16, 0xcc
thunk2:  push 0                     # only ever reached through the data pointer below (like a static-initializer thunk)
         call helper
         add esp, 4
         ret
.section .rodata
ptrs:    .long thunk2
