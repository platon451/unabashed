; The assembly of the cl.exe build (msvc.cpp), which has none inline, and
; of the clang-cl build. The shell links no CRT.
;   $ ml64 -nologo -c src/msvc_amd64.asm
; This is free and unencumbered software released into the public domain.

; A jump buffer: rbx rsp rbp rsi rdi r12-r15 rip, mxcsr and the x87
; control word, xmm6-xmm15. The offsets are those of the CRT's
; _JUMP_BUFFER, whose first word, the frame for SEH unwinding, is zero:
; jmpback never unwinds.

.code

; int _setjmp(void *buf): cl.exe knows the name, and compiles callers for
; a function that returns twice. It calls the second name. The third is
; for clang-cl.
_setjmp PROC
__intrinsic_setjmp LABEL PROC
jmpsetasm LABEL PROC
        xor     eax, eax
        mov     [rcx+00h], rax
        mov     [rcx+08h], rbx
        lea     r8, [rsp+8]             ; as after the return
        mov     [rcx+10h], r8
        mov     [rcx+18h], rbp
        mov     [rcx+20h], rsi
        mov     [rcx+28h], rdi
        mov     [rcx+30h], r12
        mov     [rcx+38h], r13
        mov     [rcx+40h], r14
        mov     [rcx+48h], r15
        mov     r8, [rsp]
        mov     [rcx+50h], r8
        stmxcsr DWORD PTR [rcx+58h]
        fnstcw  WORD PTR [rcx+5ch]
        movups  [rcx+60h], xmm6
        movups  [rcx+70h], xmm7
        movups  [rcx+80h], xmm8
        movups  [rcx+90h], xmm9
        movups  [rcx+0a0h], xmm10
        movups  [rcx+0b0h], xmm11
        movups  [rcx+0c0h], xmm12
        movups  [rcx+0d0h], xmm13
        movups  [rcx+0e0h], xmm14
        movups  [rcx+0f0h], xmm15
        ret
_setjmp ENDP
PUBLIC __intrinsic_setjmp
PUBLIC jmpsetasm

; void jmpbackasm(void *buf): return 1 from the _setjmp that filled buf.
jmpbackasm PROC
        mov     rbx, [rcx+08h]
        mov     rbp, [rcx+18h]
        mov     rsi, [rcx+20h]
        mov     rdi, [rcx+28h]
        mov     r12, [rcx+30h]
        mov     r13, [rcx+38h]
        mov     r14, [rcx+40h]
        mov     r15, [rcx+48h]
        ldmxcsr DWORD PTR [rcx+58h]
        fldcw   WORD PTR [rcx+5ch]
        movups  xmm6,  [rcx+60h]
        movups  xmm7,  [rcx+70h]
        movups  xmm8,  [rcx+80h]
        movups  xmm9,  [rcx+90h]
        movups  xmm10, [rcx+0a0h]
        movups  xmm11, [rcx+0b0h]
        movups  xmm12, [rcx+0c0h]
        movups  xmm13, [rcx+0d0h]
        movups  xmm14, [rcx+0e0h]
        movups  xmm15, [rcx+0f0h]
        mov     r8, [rcx+50h]
        mov     rsp, [rcx+10h]
        mov     eax, 1
        jmp     r8
jmpbackasm ENDP

; Called on entry to a function whose frame exceeds a page, with its size
; in rax: touch each page in order, so that the guard page moves down.
; Preserves every register; the caller then lowers rsp itself.
__chkstk PROC
        push    rcx
        push    rax
        lea     rcx, [rsp+18h]          ; the caller's rsp
        cmp     rax, 1000h
        jb      last
next:   sub     rcx, 1000h
        test    [rcx], rcx
        sub     rax, 1000h
        cmp     rax, 1000h
        jae     next
last:   sub     rcx, rax
        test    [rcx], rcx
        pop     rax
        pop     rcx
        ret
__chkstk ENDP

END
