.intel_syntax noprefix
.text
.globl a
a: push ebp
   mov ebp, esp
   call b
   pop ebp
   ret
   int3
   int3
b: push ebp
   mov ebp, esp
   call c
   jmp d              # tail call
c: ret
d: call dword ptr [0x404000]   # indirect (not an import here)
   ret
