EXTERN ProxyResolve:PROC
EXTERN g_proxyProcs:QWORD

.code

ProxySlowPath PROC FRAME
    mov [rsp+8], rcx
    mov [rsp+10h], rdx
    mov [rsp+18h], r8
    mov [rsp+20h], r9
    sub rsp, 68h
    .allocstack 68h
    .endprolog
    movdqu xmmword ptr [rsp+20h], xmm0
    movdqu xmmword ptr [rsp+30h], xmm1
    movdqu xmmword ptr [rsp+40h], xmm2
    movdqu xmmword ptr [rsp+50h], xmm3
    mov ecx, eax
    call ProxyResolve
    movdqu xmm0, xmmword ptr [rsp+20h]
    movdqu xmm1, xmmword ptr [rsp+30h]
    movdqu xmm2, xmmword ptr [rsp+40h]
    movdqu xmm3, xmmword ptr [rsp+50h]
    mov rcx, [rsp+70h]
    mov rdx, [rsp+78h]
    mov r8, [rsp+80h]
    mov r9, [rsp+88h]
    test rax, rax
    jz ProxyFail
    add rsp, 68h
    db 48h
    jmp rax
ProxyFail:
    mov eax, 80004005h
    add rsp, 68h
    ret
ProxySlowPath ENDP

DEFINE_PROXY MACRO idx
ProxyStub_&idx PROC
    mov rax, qword ptr [g_proxyProcs + idx * 8]
    test rax, rax
    jz short slow_&idx
    jmp rax
slow_&idx:
    mov eax, idx
    jmp ProxySlowPath
ProxyStub_&idx ENDP
PUBLIC ProxyStub_&idx
ENDM

DEFINE_PROXY 0
DEFINE_PROXY 1
DEFINE_PROXY 2
DEFINE_PROXY 3
DEFINE_PROXY 4
DEFINE_PROXY 5
DEFINE_PROXY 6
DEFINE_PROXY 7
DEFINE_PROXY 8
DEFINE_PROXY 9
DEFINE_PROXY 10
DEFINE_PROXY 11
DEFINE_PROXY 12
DEFINE_PROXY 13
DEFINE_PROXY 14
DEFINE_PROXY 15
DEFINE_PROXY 16
DEFINE_PROXY 17
DEFINE_PROXY 18
DEFINE_PROXY 19
DEFINE_PROXY 20
DEFINE_PROXY 21
DEFINE_PROXY 22
DEFINE_PROXY 23
DEFINE_PROXY 24
DEFINE_PROXY 25
DEFINE_PROXY 26
DEFINE_PROXY 27
DEFINE_PROXY 28

END
